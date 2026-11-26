#pragma once

#include <memory>

#include "mongo/bson/bsonobj.h"
#include "mongo/db/exec/plan_stage.h"
#include "mongo/db/exec/working_set.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/query/canonical_query.h"

namespace mongo {

// Drives a tree of PlanStages and hands out finished documents one by one. Owns everything the
// plan needs: the stages, the WorkingSet and the CanonicalQuery whose filter the stages point to.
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

private:
    OperationContext* opCtx_;
    std::unique_ptr<CanonicalQuery> query_;
    std::unique_ptr<WorkingSet> workingSet_;
    std::unique_ptr<PlanStage> root_;
    NamespaceString nss_;
};

} // namespace mongo
