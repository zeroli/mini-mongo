#pragma once

#include <memory>

#include "mongo/base/status_with.h"
#include "mongo/db/catalog/collection.h"
#include "mongo/db/query/canonical_query.h"
#include "mongo/db/query/plan_executor.h"

namespace mongo {

// Builds the plan for a find:
//     COLLSCAN(filter) -> SORT(top-k when limited) -> SKIP -> LIMIT -> PROJECTION
// Stages that are not needed are omitted; a missing collection yields an EOF plan.
// Step 11 replaces this fixed shape with a planner that can choose index scans.
std::unique_ptr<PlanExecutor> getExecutorFind(OperationContext* opCtx,
                                              const Collection* collection,
                                              std::unique_ptr<CanonicalQuery> query);

} // namespace mongo
