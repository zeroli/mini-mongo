#pragma once

#include <string>
#include <vector>

#include "mongo/base/status_with.h"
#include "mongo/db/catalog/index_catalog.h"
#include "mongo/db/matcher/expression.h"
#include "mongo/db/query/index_bounds.h"

namespace mongo {

// One way to answer a query: a collection scan, or an index scan plus FETCH. Sort, skip, limit
// and projection are stacked on top by the stage builder in get_executor.cpp.
struct QuerySolution {
    // nullptr for a collection scan.
    const IndexCatalogEntry* index = nullptr;
    IndexBounds bounds;
    int direction = 1;
    // Predicates the bounds do not answer exactly; FETCH checks them on the document.
    std::vector<const MatchExpression*> residual;
    // The index order does not give the requested sort, so a SORT stage is needed.
    bool hasBlockingSort = false;

    // "IXSCAN { a: 1 }" or "COLLSCAN".
    std::string summary() const;
};

struct QueryPlannerParams {
    std::vector<const IndexCatalogEntry*> indexes;
    // {a: 1} to force an index by key pattern, {$hint: "a_1"} by name, {$natural: 1} for a
    // collection scan. Empty for no hint.
    BSONObj hint;
};

// Enumerates the plans for a query, following src/mongo/db/query/query_planner.cpp in a much
// reduced form: only top-level conjunctions of $eq/$lt/$lte/$gt/$gte/$in are turned into bounds,
// and each candidate uses a single index ($or plans and index intersection are not supported).
//
// An index is a candidate if a predicate constrains its first field, or if it can return the
// documents in the requested sort order. With no candidate, the answer is a collection scan.
class QueryPlanner {
public:
    static StatusWith<std::vector<QuerySolution>> plan(const MatchExpression* filter,
                                                       const BSONObj& sort,
                                                       const QueryPlannerParams& params);
};

} // namespace mongo
