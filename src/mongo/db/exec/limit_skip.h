#pragma once

#include <memory>

#include "mongo/db/exec/plan_stage.h"

namespace mongo {

// Discards the first `toSkip` results of its child.
class SkipStage : public PlanStage {
public:
    SkipStage(OperationContext* opCtx, WorkingSet* workingSet, std::unique_ptr<PlanStage> child, long long toSkip)
        : PlanStage("SKIP", opCtx), workingSet_(workingSet), toSkip_(toSkip) {
        children_.push_back(std::move(child));
    }

    bool isEOF() override {
        return children_[0]->isEOF();
    }

protected:
    StageState doWork(WorkingSetID* out) override;
    void appendStageDetails(BSONObjBuilder& builder) const override;

private:
    WorkingSet* workingSet_;
    long long toSkip_;
    long long skipped_ = 0;
};

// Returns at most `limit` results, then reports EOF without asking its child for more.
class LimitStage : public PlanStage {
public:
    LimitStage(OperationContext* opCtx, std::unique_ptr<PlanStage> child, long long limit)
        : PlanStage("LIMIT", opCtx), limit_(limit) {
        children_.push_back(std::move(child));
    }

    bool isEOF() override {
        return returned_ >= limit_ || children_[0]->isEOF();
    }

protected:
    StageState doWork(WorkingSetID* out) override;
    void appendStageDetails(BSONObjBuilder& builder) const override;

private:
    long long limit_;
    long long returned_ = 0;
};

} // namespace mongo
