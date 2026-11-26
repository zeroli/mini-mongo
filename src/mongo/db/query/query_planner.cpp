#include "mongo/db/query/query_planner.h"

#include <optional>

#include "mongo/db/matcher/expression_leaf.h"
#include "mongo/db/query/index_bounds_builder.h"

namespace mongo {

namespace {

using index_bounds_builder::Tightness;

// The leaves of the top-level conjunction: {a: 1, b: {$gt: 2, $lt: 5}} gives three.
void collectPredicates(const MatchExpression* expr, std::vector<const MatchExpression*>& out) {
    if (expr->matchType() == MatchExpression::AND) {
        for (std::size_t i = 0; i < expr->numChildren(); ++i) {
            collectPredicates(expr->getChild(i), out);
        }
    } else if (expr->matchType() != MatchExpression::ALWAYS_TRUE) {
        out.push_back(expr);
    }
}

const std::string& pathOf(const MatchExpression* expr) {
    return static_cast<const PathMatchExpression*>(expr)->path();
}

std::vector<std::string_view> splitPath(std::string_view path) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t dot = path.find('.', start);
        parts.push_back(path.substr(start, dot - start));
        if (dot == std::string_view::npos) {
            return parts;
        }
        start = dot + 1;
    }
}

// Two fields of one key can only both be bounded if they do not go through the same array: for
// {"x.a": 1, "x.b": 1} the document {x: [{a: 1, b: 2}, {a: 3, b: 4}]} matches {"x.a": 1, "x.b": 4},
// yet no single key holds both 1 and 4.
bool shareMultikeyPrefix(const std::string& left,
                         const MultikeyComponents& leftMultikey,
                         const std::string& right,
                         const MultikeyComponents& rightMultikey) {
    const auto leftParts = splitPath(left);
    const auto rightParts = splitPath(right);
    std::size_t common = 0;
    while (common < leftParts.size() && common < rightParts.size() && leftParts[common] == rightParts[common]) {
        ++common;
    }
    for (const MultikeyComponents* components : {&leftMultikey, &rightMultikey}) {
        for (const std::size_t component : *components) {
            if (component < common) {
                return true;
            }
        }
    }
    return false;
}

bool containsNullPoint(const std::vector<Interval>& intervals) {
    for (const Interval& interval : intervals) {
        if (interval.start.type() == jstNULL || interval.end.type() == jstNULL) {
            return true;
        }
    }
    return false;
}

// 1 or -1 if scanning the index in that direction returns documents in `sort` order, else 0.
// Leading fields bounded to a single value can be skipped: with {a: 5}, index {a: 1, b: 1} is
// ordered by b.
int sortDirection(const IndexCatalogEntry* index, const IndexBounds& bounds, const BSONObj& sort) {
    if (sort.isEmpty()) {
        return 0;
    }
    const BSONObj& keyPattern = index->descriptor()->keyPattern();
    std::vector<BSONElement> keyFields;
    for (const BSONElement& field : keyPattern) {
        keyFields.push_back(field);
    }
    std::size_t keyIndex = 0;
    int direction = 0;
    for (const BSONElement& sortField : sort) {
        while (keyIndex < keyFields.size() &&
               keyFields[keyIndex].fieldNameStringData() != sortField.fieldNameStringData() &&
               bounds.fields[keyIndex].isPoint()) {
            ++keyIndex;
        }
        if (keyIndex >= keyFields.size() ||
            keyFields[keyIndex].fieldNameStringData() != sortField.fieldNameStringData()) {
            return 0;
        }
        // A multikey field has several keys per document, so its order is not the document order.
        if (!index->getMultikeyPaths()[keyIndex].empty()) {
            return 0;
        }
        const int fieldDirection = (keyFields[keyIndex].numberDouble() < 0 ? -1 : 1) * (sortField.numberDouble() < 0 ? -1 : 1);
        if (direction != 0 && fieldDirection != direction) {
            return 0;
        }
        direction = fieldDirection;
        ++keyIndex;
    }
    return direction;
}

std::optional<QuerySolution> planForIndex(const IndexCatalogEntry* index,
                                          const std::vector<const MatchExpression*>& predicates,
                                          const BSONObj& sort,
                                          bool forced) {
    const IndexDescriptor* descriptor = index->descriptor();
    const std::vector<std::string>& fields = descriptor->fieldNames();
    const MultikeyPaths& multikeyPaths = index->getMultikeyPaths();
    std::vector<bool> answered(predicates.size(), false);
    std::vector<std::size_t> boundedFields;

    QuerySolution solution;
    solution.index = index;
    std::size_t field = 0;
    for (const BSONElement& keyField : descriptor->keyPattern()) {
        const std::string& path = fields[field];
        std::vector<std::size_t> candidates;
        for (std::size_t i = 0; i < predicates.size(); ++i) {
            if (index_bounds_builder::canUseIndex(predicates[i]) && pathOf(predicates[i]) == path) {
                candidates.push_back(i);
            }
        }
        bool canBound = !candidates.empty();
        for (const std::size_t other : boundedFields) {
            if (shareMultikeyPrefix(path, multikeyPaths[field], fields[other], multikeyPaths[other])) {
                canBound = false;
            }
        }

        std::vector<Interval> intervals{Interval::allValues()};
        if (canBound) {
            // Intersecting is only valid if each document has one value here; on a multikey field
            // {a: {$gt: 3, $lt: 6}} matches [1, 9] although no element lies in (3, 6).
            const std::size_t used = multikeyPaths[field].empty() ? candidates.size() : 1;
            std::vector<Interval> bounded;
            std::vector<std::size_t> exact;
            for (std::size_t c = 0; c < used; ++c) {
                Tightness tightness;
                std::vector<Interval> translated = index_bounds_builder::translate(predicates[candidates[c]], &tightness);
                bounded = c == 0 ? std::move(translated) : index_bounds_builder::intersect(bounded, translated);
                if (tightness == Tightness::kExact) {
                    exact.push_back(candidates[c]);
                }
            }
            // A sparse index lacks the documents that would match null.
            if (!(descriptor->isSparse() && containsNullPoint(bounded))) {
                intervals = std::move(bounded);
                for (const std::size_t i : exact) {
                    answered[i] = true;
                }
                boundedFields.push_back(field);
            }
        }
        const int direction = keyField.numberDouble() < 0 ? -1 : 1;
        solution.bounds.fields.push_back(
            OrderedIntervalList{path, index_bounds_builder::alignWithDirection(std::move(intervals), direction)});
        ++field;
    }

    const bool firstFieldBounded = !boundedFields.empty() && boundedFields.front() == 0;
    const int providedSort = sortDirection(index, solution.bounds, sort);
    // A sparse index cannot serve a full scan: documents without the field are not in it.
    const bool usable = firstFieldBounded || (providedSort != 0 && !descriptor->isSparse());
    if (!usable && !forced) {
        return std::nullopt;
    }
    if (providedSort != 0) {
        solution.direction = providedSort;
    } else if (!sort.isEmpty()) {
        solution.hasBlockingSort = true;
    }
    for (std::size_t i = 0; i < predicates.size(); ++i) {
        if (!answered[i]) {
            solution.residual.push_back(predicates[i]);
        }
    }
    return solution;
}

QuerySolution collectionScan(const std::vector<const MatchExpression*>& predicates, const BSONObj& sort, int direction) {
    QuerySolution solution;
    solution.direction = direction;
    solution.residual = predicates;
    solution.hasBlockingSort = !sort.isEmpty();
    return solution;
}

} // namespace

std::string QuerySolution::summary() const {
    return index ? "IXSCAN " + index->descriptor()->keyPattern().toString() : "COLLSCAN";
}

StatusWith<std::vector<QuerySolution>> QueryPlanner::plan(const MatchExpression* filter,
                                                          const BSONObj& sort,
                                                          const QueryPlannerParams& params) {
    std::vector<const MatchExpression*> predicates;
    collectPredicates(filter, predicates);

    if (!params.hint.isEmpty()) {
        const BSONElement hint = params.hint.firstElement();
        if (hint.fieldNameStringData() == "$natural") {
            return std::vector<QuerySolution>{collectionScan(predicates, sort, hint.numberDouble() < 0 ? -1 : 1)};
        }
        for (const IndexCatalogEntry* index : params.indexes) {
            const IndexDescriptor* descriptor = index->descriptor();
            const bool matches = hint.fieldNameStringData() == "$hint"
                ? descriptor->indexName() == hint.valueStringData()
                : descriptor->keyPattern().woCompare(params.hint) == 0;
            if (matches) {
                return std::vector<QuerySolution>{*planForIndex(index, predicates, sort, true)};
            }
        }
        return Status(ErrorCodes::BadValue,
                      "error processing query: planner returned error :: caused by :: hint provided does not "
                      "correspond to an existing index");
    }

    std::vector<QuerySolution> solutions;
    for (const IndexCatalogEntry* index : params.indexes) {
        if (auto solution = planForIndex(index, predicates, sort, false)) {
            solutions.push_back(std::move(*solution));
        }
    }
    if (solutions.empty()) {
        solutions.push_back(collectionScan(predicates, sort, 1));
    }
    return solutions;
}

} // namespace mongo
