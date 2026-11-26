#include "mongo/db/query/get_executor.h"

#include "mongo/db/exec/collection_scan.h"
#include "mongo/db/exec/fetch.h"
#include "mongo/db/exec/idhack.h"
#include "mongo/db/exec/index_scan.h"
#include "mongo/db/exec/limit_skip.h"
#include "mongo/db/exec/multi_plan.h"
#include "mongo/db/exec/projection.h"
#include "mongo/db/exec/sort.h"
#include "mongo/db/query/query_planner.h"

namespace mongo {

namespace {

// An empty filter needs no per-document check.
const MatchExpression* filterOrNull(const MatchExpression& query) {
    return query.matchType() == MatchExpression::AND && query.numChildren() == 0 ? nullptr : &query;
}

QueryPlannerParams plannerParams(const Collection* collection, const BSONObj& hint) {
    QueryPlannerParams params;
    params.indexes = collection->getIndexCatalog()->getEntries();
    params.hint = hint;
    return params;
}

// The part of a solution that produces documents: COLLSCAN, or IXSCAN -> FETCH.
std::unique_ptr<PlanStage> buildScan(OperationContext* opCtx,
                                     const Collection* collection,
                                     WorkingSet* workingSet,
                                     const QuerySolution& solution,
                                     const MatchExpression& query) {
    if (!solution.index) {
        return std::make_unique<CollectionScan>(
            opCtx, collection, workingSet, filterOrNull(query), solution.direction > 0);
    }
    auto scan = std::make_unique<IndexScan>(
        opCtx, collection, workingSet, IndexScanParams{solution.index, solution.bounds, solution.direction});
    return std::make_unique<FetchStage>(opCtx, workingSet, std::move(scan), collection, solution.residual);
}

std::unique_ptr<PlanStage> addFindStages(OperationContext* opCtx,
                                         WorkingSet* workingSet,
                                         std::unique_ptr<PlanStage> root,
                                         const CanonicalQuery& query,
                                         bool needsSort) {
    const FindCommandRequest& request = query.request();
    if (needsSort) {
        // The sort only needs to keep the first skip + limit results.
        const std::size_t topK = request.limit ? static_cast<std::size_t>(request.skip + *request.limit) : 0;
        root = std::make_unique<SortStage>(opCtx, workingSet, std::move(root), query.sortPattern(), topK);
    }
    if (request.skip > 0) {
        root = std::make_unique<SkipStage>(opCtx, workingSet, std::move(root), request.skip);
    }
    if (request.limit) {
        root = std::make_unique<LimitStage>(opCtx, std::move(root), *request.limit);
    }
    if (query.projection()) {
        root = std::make_unique<ProjectionStage>(
            opCtx, workingSet, std::move(root), *query.projection(), request.projection);
    }
    return root;
}

} // namespace

std::unique_ptr<PlanExecutor> getExecutorFind(OperationContext* opCtx,
                                              const Collection* collection,
                                              std::unique_ptr<CanonicalQuery> query) {
    auto workingSet = std::make_unique<WorkingSet>();
    const FindCommandRequest& request = query->request();
    const NamespaceString nss = query->nss();

    if (!collection) {
        return std::make_unique<PlanExecutor>(
            opCtx, std::move(query), std::move(workingSet), std::make_unique<EOFStage>(opCtx), nss);
    }

    std::unique_ptr<PlanStage> root;
    if (request.hint.isEmpty() && IDHackStage::supportsQuery(request.filter)) {
        root = addFindStages(opCtx,
                             workingSet.get(),
                             std::make_unique<IDHackStage>(opCtx, collection, workingSet.get(), request.filter),
                             *query,
                             !query->sortPattern().empty());
    } else {
        const std::vector<QuerySolution> solutions =
            uassertStatusOK(QueryPlanner::plan(query->root(), request.sort, plannerParams(collection, request.hint)));
        const auto buildTree = [&](const QuerySolution& solution) {
            return addFindStages(opCtx,
                                 workingSet.get(),
                                 buildScan(opCtx, collection, workingSet.get(), solution, *query->root()),
                                 *query,
                                 solution.hasBlockingSort);
        };
        if (solutions.size() == 1) {
            root = buildTree(solutions.front());
        } else {
            auto multiPlan =
                std::make_unique<MultiPlanStage>(opCtx, workingSet.get(), collection->numRecords(opCtx));
            for (const QuerySolution& solution : solutions) {
                multiPlan->addPlan(buildTree(solution), solution.hasBlockingSort);
            }
            root = std::move(multiPlan);
        }
    }
    return std::make_unique<PlanExecutor>(opCtx, std::move(query), std::move(workingSet), std::move(root), nss);
}

std::unique_ptr<PlanStage> getScanForWrite(OperationContext* opCtx,
                                           const Collection* collection,
                                           WorkingSet* workingSet,
                                           const BSONObj& rawQuery,
                                           const MatchExpression& query) {
    if (IDHackStage::supportsQuery(rawQuery)) {
        return std::make_unique<IDHackStage>(opCtx, collection, workingSet, rawQuery);
    }
    const std::vector<QuerySolution> solutions =
        uassertStatusOK(QueryPlanner::plan(&query, BSONObj(), plannerParams(collection, BSONObj())));
    if (solutions.size() == 1) {
        return buildScan(opCtx, collection, workingSet, solutions.front(), query);
    }
    auto multiPlan = std::make_unique<MultiPlanStage>(opCtx, workingSet, collection->numRecords(opCtx));
    for (const QuerySolution& solution : solutions) {
        multiPlan->addPlan(buildScan(opCtx, collection, workingSet, solution, query), false);
    }
    return multiPlan;
}

} // namespace mongo
