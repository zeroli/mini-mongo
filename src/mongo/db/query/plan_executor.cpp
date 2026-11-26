#include "mongo/db/query/plan_executor.h"

#include <thread>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/exec/multi_plan.h"
#include "mongo/db/query/query_knobs.h"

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
        maybeYield();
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
                yield();
                break;
        }
    }
}

void PlanExecutor::maybeYield() {
    const auto now = std::chrono::steady_clock::now();
    if (++worksSinceYield_ < internalQueryExecYieldIterations.load() &&
        now - lastYield_ < std::chrono::milliseconds(internalQueryExecYieldPeriodMS.load())) {
        return;
    }
    if (!opCtx_->lockState()->isLocked()) {
        // Nothing to give away.
        worksSinceYield_ = 0;
        lastYield_ = now;
        return;
    }
    yield();
}

void PlanExecutor::yield() {
    worksSinceYield_ = 0;
    saveState();
    Locker* locker = opCtx_->lockState();
    // Inside a unit of work or under a recursively held lock, giving the locks away would let
    // others see or change what the caller relies on.
    if (locker->isLocked() && locker->canSaveLockState() && !opCtx_->recoveryUnit()->inUnitOfWork()) {
        Locker::LockSnapshot snapshot;
        locker->saveLockStateAndUnlock(&snapshot);
        ++numYields_;
        if (onYieldForTest_) {
            onYieldForTest_();
        } else {
            std::this_thread::yield();
        }
        locker->restoreLockState(snapshot);
    }
    lastYield_ = std::chrono::steady_clock::now();
    restoreState();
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

namespace {

// The plan that actually ran: a decided MULTI_PLAN stands for its winner.
const PlanStage* executedPlan(const PlanStage* root) {
    const auto* multiPlan = dynamic_cast<const MultiPlanStage*>(root);
    return multiPlan && multiPlan->hasPicked() ? multiPlan->bestPlan() : root;
}

} // namespace

BSONObj PlanExecutor::explain() const {
    BSONObjBuilder builder;
    executedPlan(root_.get())->explain(builder);
    return builder.obj();
}

BSONObj PlanExecutor::explainQueryPlanner() const {
    BSONObjBuilder builder;
    {
        BSONObjBuilder winning(builder.subobjStart("winningPlan"));
        executedPlan(root_.get())->explainPlan(winning);
    }
    BSONArrayBuilder rejected(builder.subarrayStart("rejectedPlans"));
    if (const auto* multiPlan = dynamic_cast<const MultiPlanStage*>(root_.get())) {
        for (const auto& plan : multiPlan->rejectedPlans()) {
            BSONObjBuilder planBuilder(rejected.subobjStart());
            plan->explainPlan(planBuilder);
        }
    }
    rejected.done();
    return builder.obj();
}

} // namespace mongo
