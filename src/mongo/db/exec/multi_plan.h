#pragma once

#include <deque>
#include <string>
#include <vector>

#include "mongo/db/exec/plan_stage.h"

namespace mongo {

// MULTI_PLAN: picks the best of several candidate plans by running them, not by estimating.
//
// On the first work() call every candidate is worked in round-robin until one of them reaches EOF,
// one has produced kMaxResults results, or each has done maxWorks units of work. Each plan is then
// scored by its productivity (results per unit of work), with bonuses for reaching EOF and for
// not needing a blocking SORT. The winner keeps running; the results it produced during the
// trial are returned first, so no work is wasted. Losers are kept only for explain.
class MultiPlanStage : public PlanStage {
public:
    // MongoDB's internalQueryPlanEvaluationMaxResults.
    static constexpr std::size_t kMaxResults = 101;

    MultiPlanStage(OperationContext* opCtx, WorkingSet* workingSet, long long numRecords);

    void addPlan(std::unique_ptr<PlanStage> root, bool hasBlockingSort);

    // Runs the trial; called by the first work().
    void pickBestPlan();

    bool hasPicked() const {
        return picked_;
    }

    // Valid after pickBestPlan().
    const PlanStage* bestPlan() const {
        return children_.front().get();
    }

    const std::vector<std::unique_ptr<PlanStage>>& rejectedPlans() const {
        return rejected_;
    }

    // The score each candidate got, in the order they were added.
    const std::vector<double>& scores() const {
        return scores_;
    }

    bool isEOF() override;

protected:
    StageState doWork(WorkingSetID* out) override;

private:
    WorkingSet* workingSet_;
    std::size_t maxWorks_;
    std::vector<bool> hasBlockingSort_;
    bool picked_ = false;
    std::deque<WorkingSetID> buffered_;
    std::vector<std::unique_ptr<PlanStage>> rejected_;
    std::vector<double> scores_;
};

} // namespace mongo
