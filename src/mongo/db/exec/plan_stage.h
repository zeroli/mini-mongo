#pragma once

#include <cstddef>
#include <memory>
#include <vector>

#include "mongo/db/exec/working_set.h"
#include "mongo/db/operation_context.h"

namespace mongo {

class BSONObjBuilder;

// Counters every stage keeps; explain output reports them.
struct CommonStats {
    std::size_t works = 0;
    std::size_t advanced = 0;
    std::size_t needTime = 0;
    bool isEOF = false;
};

// One node of a query plan, e.g. COLLSCAN -> SORT -> LIMIT -> PROJECTION.
//
// Execution is pull-based and incremental: each call to work() does a small, bounded amount of
// work and reports what happened. A stage that needs more input before producing a result
// returns NEED_TIME instead of looping. This lets the executor interleave plans (Step 11's
// multi-planner runs candidates side by side) and yield locks between calls (Step 15).
class PlanStage {
public:
    enum StageState {
        ADVANCED,    // *out holds a new result.
        IS_EOF,      // No more results.
        NEED_TIME,   // Made progress, but no result yet; call work() again.
        NEED_YIELD,  // The executor should save, yield and restore before calling work() again.
    };

    PlanStage(const char* stageType, OperationContext* opCtx) : stageType_(stageType), opCtx_(opCtx) {}
    virtual ~PlanStage() = default;

    PlanStage(const PlanStage&) = delete;
    PlanStage& operator=(const PlanStage&) = delete;

    StageState work(WorkingSetID* out);

    virtual bool isEOF() = 0;

    // Prepare for and recover from the storage engine state changing underneath, e.g. between
    // getMore commands. Children are saved/restored before their parent.
    void saveState();
    void restoreState();

    // A cursor lives longer than the operation that created it; each getMore brings its own
    // OperationContext.
    void detachFromOperationContext();
    void reattachToOperationContext(OperationContext* opCtx);

    const char* stageType() const {
        return stageType_;
    }

    const CommonStats& getCommonStats() const {
        return stats_;
    }

    const std::vector<std::unique_ptr<PlanStage>>& getChildren() const {
        return children_;
    }

    // Appends {stage: "SORT", <details>, nReturned, works, ..., inputStage: {...}}.
    void explain(BSONObjBuilder& builder) const;

    // Only the plan's shape, without statistics: what queryPlanner.winningPlan shows.
    void explainPlan(BSONObjBuilder& builder) const;

protected:
    virtual StageState doWork(WorkingSetID* out) = 0;
    virtual void doSaveState() {}
    virtual void doRestoreState() {}

    // What the stage does, such as the filter, sort pattern or index bounds.
    virtual void appendPlanDetails(BSONObjBuilder&) const {}

    // Stage-specific statistics such as docsExamined.
    virtual void appendStageDetails(BSONObjBuilder&) const {}

    OperationContext* opCtx() const {
        return opCtx_;
    }

    std::vector<std::unique_ptr<PlanStage>> children_;

private:
    const char* stageType_;
    OperationContext* opCtx_;
    CommonStats stats_;
};

// Produces nothing; the plan for a query on a collection that does not exist.
class EOFStage : public PlanStage {
public:
    explicit EOFStage(OperationContext* opCtx) : PlanStage("EOF", opCtx) {}

    bool isEOF() override {
        return true;
    }

protected:
    StageState doWork(WorkingSetID*) override {
        return IS_EOF;
    }
};

} // namespace mongo
