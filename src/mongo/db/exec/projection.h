#pragma once

#include <memory>

#include "mongo/db/exec/plan_stage.h"
#include "mongo/db/query/projection.h"

namespace mongo {

// Applies a find() projection to each result of its child.
class ProjectionStage : public PlanStage {
public:
    ProjectionStage(OperationContext* opCtx,
                    WorkingSet* workingSet,
                    std::unique_ptr<PlanStage> child,
                    const Projection& projection,
                    BSONObj spec)
        : PlanStage("PROJECTION", opCtx), workingSet_(workingSet), projection_(projection), spec_(std::move(spec)) {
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
    Projection projection_;
    BSONObj spec_;
};

} // namespace mongo
