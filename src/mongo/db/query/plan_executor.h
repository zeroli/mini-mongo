#pragma once

#include <chrono>
#include <functional>
#include <memory>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/exec/plan_stage.h"
#include "mongo/db/exec/working_set.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/query/canonical_query.h"

namespace mongo {

// Drives a tree of PlanStages and hands out finished documents one by one. Owns everything the
// plan needs: the stages, the WorkingSet and the CanonicalQuery whose filter the stages point to.
//
// A long query must not starve writers, so the executor yields: every
// internalQueryExecYieldIterations work() calls or internalQueryExecYieldPeriodMS milliseconds it
// saves the plan, releases all locks, lets other operations run, takes the locks back and
// restores the plan. The query then sees writes that happened meanwhile, and it fails with
// QueryPlanKilled if its collection or index was dropped.
class PlanExecutor {
public:
    enum ExecState { ADVANCED, IS_EOF };

    PlanExecutor(OperationContext* opCtx,
                 std::unique_ptr<CanonicalQuery> query,
                 std::unique_ptr<WorkingSet> workingSet,
                 std::unique_ptr<PlanStage> root,
                 NamespaceString nss);

    // Calls work() on the root until it produces a result or finishes. May throw, e.g. if the
    // sort runs out of memory.
    ExecState getNext(BSONObj* out, RecordId* recordId = nullptr);

    bool isEOF() {
        return root_->isEOF();
    }

    // Between getMore commands: release storage resources and the operation.
    void saveState();
    void detachFromOperationContext();
    void reattachToOperationContext(OperationContext* opCtx);
    // Throws QueryPlanKilled if the plan cannot continue.
    void restoreState();

    const NamespaceString& nss() const {
        return nss_;
    }

    const CanonicalQuery* getCanonicalQuery() const {
        return query_.get();
    }

    PlanStage* getRootStage() const {
        return root_.get();
    }

    // {stage: ..., inputStage: {...}} with execution statistics. For a MULTI_PLAN race, the
    // winning plan.
    BSONObj explain() const;

    // {winningPlan: {...}, rejectedPlans: [...]}: plan shapes without statistics.
    BSONObj explainQueryPlanner() const;

    // How often the executor released its locks.
    long long numYields() const {
        return numYields_;
    }

    // Runs `hook` instead of a plain thread yield while the locks are released, so a test can do
    // conflicting work at exactly that moment. The hook must not throw.
    void setOnYieldForTest(std::function<void()> hook) {
        onYieldForTest_ = std::move(hook);
    }

private:
    // Yields if it is time to.
    void maybeYield();
    // Saves the plan, releases the locks if allowed, reacquires them and restores the plan.
    void yield();

    OperationContext* opCtx_;
    std::unique_ptr<CanonicalQuery> query_;
    std::unique_ptr<WorkingSet> workingSet_;
    std::unique_ptr<PlanStage> root_;
    NamespaceString nss_;
    int worksSinceYield_ = 0;
    std::chrono::steady_clock::time_point lastYield_ = std::chrono::steady_clock::now();
    long long numYields_ = 0;
    std::function<void()> onYieldForTest_;
};

} // namespace mongo
