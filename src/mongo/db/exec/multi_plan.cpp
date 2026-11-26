#include "mongo/db/exec/multi_plan.h"

#include <algorithm>

#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

// MongoDB's internalQueryPlanEvaluationWorks and internalQueryPlanEvaluationCollFraction.
constexpr std::size_t kMinTrialWorks = 10'000;
constexpr double kTrialCollectionFraction = 0.3;

} // namespace

MultiPlanStage::MultiPlanStage(OperationContext* opCtx, WorkingSet* workingSet, long long numRecords)
    : PlanStage("MULTI_PLAN", opCtx),
      workingSet_(workingSet),
      maxWorks_(std::max(kMinTrialWorks, static_cast<std::size_t>(kTrialCollectionFraction * numRecords))) {}

void MultiPlanStage::addPlan(std::unique_ptr<PlanStage> root, bool hasBlockingSort) {
    invariant(!picked_);
    children_.push_back(std::move(root));
    hasBlockingSort_.push_back(hasBlockingSort);
}

void MultiPlanStage::pickBestPlan() {
    invariant(!picked_ && !children_.empty());
    const std::size_t numPlans = children_.size();
    std::vector<std::deque<WorkingSetID>> results(numPlans);
    std::vector<bool> finished(numPlans, false);

    bool stop = false;
    for (std::size_t round = 0; round < maxWorks_ && !stop; ++round) {
        for (std::size_t i = 0; i < numPlans; ++i) {
            if (finished[i]) {
                continue;
            }
            WorkingSetID id = kInvalidWorkingSetId;
            const StageState state = children_[i]->work(&id);
            if (state == ADVANCED) {
                results[i].push_back(id);
                stop = stop || results[i].size() >= kMaxResults;
            } else if (state == IS_EOF) {
                // One plan has all its results: there is nothing more to learn.
                finished[i] = true;
                stop = true;
            }
        }
    }

    std::size_t best = 0;
    for (std::size_t i = 0; i < numPlans; ++i) {
        const CommonStats& stats = children_[i]->getCommonStats();
        const double works = static_cast<double>(std::max<std::size_t>(stats.works, 1));
        // Tie breakers are tiny so they never outweigh a real productivity difference.
        const double epsilon = std::min(1.0 / (10 * works), 1e-4);
        double score = 1.0 + static_cast<double>(stats.advanced) / works;
        if (stats.isEOF) {
            score += 1.0;
        }
        if (!hasBlockingSort_[i]) {
            score += epsilon;
        }
        scores_.push_back(score);
        if (score > scores_[best]) {
            best = i;
        }
    }

    for (std::size_t i = 0; i < numPlans; ++i) {
        if (i == best) {
            continue;
        }
        for (const WorkingSetID id : results[i]) {
            workingSet_->free(id);
        }
    }
    buffered_ = std::move(results[best]);
    std::unique_ptr<PlanStage> winner = std::move(children_[best]);
    for (std::size_t i = 0; i < numPlans; ++i) {
        if (i != best) {
            rejected_.push_back(std::move(children_[i]));
        }
    }
    children_.clear();
    children_.push_back(std::move(winner));
    picked_ = true;
}

bool MultiPlanStage::isEOF() {
    return picked_ && buffered_.empty() && children_.front()->isEOF();
}

PlanStage::StageState MultiPlanStage::doWork(WorkingSetID* out) {
    if (!picked_) {
        pickBestPlan();
    }
    if (!buffered_.empty()) {
        *out = buffered_.front();
        buffered_.pop_front();
        return ADVANCED;
    }
    return children_.front()->work(out);
}

} // namespace mongo
