#pragma once

#include <memory>

#include "mongo/base/status_with.h"
#include "mongo/db/catalog/collection.h"
#include "mongo/db/query/canonical_query.h"
#include "mongo/db/query/plan_executor.h"

namespace mongo {

// Builds the plan for a find. {_id: value} goes straight to IDHACK. Otherwise the QueryPlanner
// lists candidate solutions, each becomes a stage tree
//     COLLSCAN | IXSCAN -> FETCH,  then SORT (if the index order does not help) -> SKIP -> LIMIT -> PROJECTION
// and several candidates are raced by a MULTI_PLAN stage. A missing collection yields an EOF plan.
// Throws on planning errors such as a hint naming no index.
std::unique_ptr<PlanExecutor> getExecutorFind(OperationContext* opCtx,
                                              const Collection* collection,
                                              std::unique_ptr<CanonicalQuery> query);

// The stage that finds the documents an update or delete will modify: IDHACK, a single plan or
// a MULTI_PLAN race. `rawQuery` is the filter as given, `query` its parsed form.
std::unique_ptr<PlanStage> getScanForWrite(OperationContext* opCtx,
                                           const Collection* collection,
                                           WorkingSet* workingSet,
                                           const BSONObj& rawQuery,
                                           const MatchExpression& query);

} // namespace mongo
