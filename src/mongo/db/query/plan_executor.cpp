#include "mongo/db/query/plan_executor.h"

#include "mongo/bson/bsonobjbuilder.h"

namespace mongo {

PlanExecutor::PlanExecutor(OperationContext* opCtx,
                           std::unique_ptr<CanonicalQuery> query,
                           std::unique_ptr<WorkingSet> workingSet,
                           std::unique_ptr<PlanStage> root,
                           NamespaceString nss)
    : opCtx_(opCtx),
      query_(std::move(query)),
      workingSet_(std::move(workingSet)),
      root_(std::move(root)),
      nss_(std::move(nss)) {}

PlanExecutor::ExecState PlanExecutor::getNext(BSONObj* out, RecordId* recordId) {
    while (true) {
        WorkingSetID id = kInvalidWorkingSetId;
        switch (root_->work(&id)) {
            case PlanStage::ADVANCED: {
                WorkingSetMember* member = workingSet_->get(id);
                *out = member->doc;
                if (recordId) {
                    *recordId = member->hasRecordId() ? member->recordId : RecordId();
                }
                workingSet_->free(id);
                return ADVANCED;
            }
            case PlanStage::IS_EOF:
                return IS_EOF;
            case PlanStage::NEED_TIME:
                break;
            case PlanStage::NEED_YIELD:
                // Real yielding releases locks here (Step 15).
                saveState();
                restoreState();
                break;
        }
    }
}

void PlanExecutor::saveState() {
    root_->saveState();
}

void PlanExecutor::restoreState() {
    root_->restoreState();
}

void PlanExecutor::detachFromOperationContext() {
    opCtx_ = nullptr;
    root_->detachFromOperationContext();
}

void PlanExecutor::reattachToOperationContext(OperationContext* opCtx) {
    opCtx_ = opCtx;
    root_->reattachToOperationContext(opCtx);
}

BSONObj PlanExecutor::explain() const {
    BSONObjBuilder builder;
    root_->explain(builder);
    return builder.obj();
}

} // namespace mongo
