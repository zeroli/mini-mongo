#include "mongo/db/exec/plan_stage.h"

#include "mongo/bson/bsonobjbuilder.h"

namespace mongo {

PlanStage::StageState PlanStage::work(WorkingSetID* out) {
    ++stats_.works;
    const StageState state = doWork(out);
    switch (state) {
        case ADVANCED:
            ++stats_.advanced;
            break;
        case NEED_TIME:
            ++stats_.needTime;
            break;
        case IS_EOF:
            stats_.isEOF = true;
            break;
        case NEED_YIELD:
            break;
    }
    return state;
}

void PlanStage::saveState() {
    for (auto& child : children_) {
        child->saveState();
    }
    doSaveState();
}

void PlanStage::restoreState() {
    for (auto& child : children_) {
        child->restoreState();
    }
    doRestoreState();
}

void PlanStage::detachFromOperationContext() {
    opCtx_ = nullptr;
    for (auto& child : children_) {
        child->detachFromOperationContext();
    }
}

void PlanStage::reattachToOperationContext(OperationContext* opCtx) {
    opCtx_ = opCtx;
    for (auto& child : children_) {
        child->reattachToOperationContext(opCtx);
    }
}

void PlanStage::explain(BSONObjBuilder& builder) const {
    builder.append("stage", stageType_);
    appendPlanDetails(builder);
    appendStageDetails(builder);
    builder.append("nReturned", static_cast<long long>(stats_.advanced));
    builder.append("works", static_cast<long long>(stats_.works));
    builder.append("needTime", static_cast<long long>(stats_.needTime));
    builder.append("isEOF", stats_.isEOF);
    if (children_.size() == 1) {
        BSONObjBuilder child(builder.subobjStart("inputStage"));
        children_[0]->explain(child);
    } else if (children_.size() > 1) {
        BSONArrayBuilder inputs(builder.subarrayStart("inputStages"));
        for (const auto& child : children_) {
            BSONObjBuilder childBuilder(inputs.subobjStart());
            child->explain(childBuilder);
        }
    }
}

void PlanStage::explainPlan(BSONObjBuilder& builder) const {
    builder.append("stage", stageType_);
    appendPlanDetails(builder);
    if (children_.size() == 1) {
        BSONObjBuilder child(builder.subobjStart("inputStage"));
        children_[0]->explainPlan(child);
    } else if (children_.size() > 1) {
        BSONArrayBuilder inputs(builder.subarrayStart("inputStages"));
        for (const auto& child : children_) {
            BSONObjBuilder childBuilder(inputs.subobjStart());
            child->explainPlan(childBuilder);
        }
    }
}

} // namespace mongo
