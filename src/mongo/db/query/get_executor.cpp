#include "mongo/db/query/get_executor.h"

#include "mongo/db/exec/collection_scan.h"
#include "mongo/db/exec/idhack.h"
#include "mongo/db/exec/limit_skip.h"
#include "mongo/db/exec/projection.h"
#include "mongo/db/exec/sort.h"

namespace mongo {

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

    // An empty filter needs no per-document check.
    const MatchExpression* filter =
        query->root()->matchType() == MatchExpression::AND && query->root()->numChildren() == 0 ? nullptr
                                                                                                  : query->root();
    std::unique_ptr<PlanStage> root;
    if (IDHackStage::supportsQuery(request.filter)) {
        root = std::make_unique<IDHackStage>(opCtx, collection, workingSet.get(), request.filter);
    } else {
        root = std::make_unique<CollectionScan>(opCtx, collection, workingSet.get(), filter);
    }

    if (!query->sortPattern().empty()) {
        // The sort only needs to keep the first skip + limit results.
        const std::size_t topK = request.limit ? static_cast<std::size_t>(request.skip + *request.limit) : 0;
        root = std::make_unique<SortStage>(opCtx, workingSet.get(), std::move(root), query->sortPattern(), topK);
    }
    if (request.skip > 0) {
        root = std::make_unique<SkipStage>(opCtx, workingSet.get(), std::move(root), request.skip);
    }
    if (request.limit) {
        root = std::make_unique<LimitStage>(opCtx, std::move(root), *request.limit);
    }
    if (query->projection()) {
        root = std::make_unique<ProjectionStage>(
            opCtx, workingSet.get(), std::move(root), *query->projection(), request.projection);
    }
    return std::make_unique<PlanExecutor>(opCtx, std::move(query), std::move(workingSet), std::move(root), nss);
}

} // namespace mongo
