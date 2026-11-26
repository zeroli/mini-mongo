#include "mongo/db/exec/limit_skip.h"

#include "mongo/bson/bsonobjbuilder.h"

namespace mongo {

PlanStage::StageState SkipStage::doWork(WorkingSetID* out) {
    WorkingSetID id = kInvalidWorkingSetId;
    const StageState state = children_[0]->work(&id);
    if (state != ADVANCED) {
        return state;
    }
    if (skipped_ < toSkip_) {
        ++skipped_;
        workingSet_->free(id);
        return NEED_TIME;
    }
    *out = id;
    return ADVANCED;
}

void SkipStage::appendStageDetails(BSONObjBuilder& builder) const {
    builder.append("skipAmount", toSkip_);
}

PlanStage::StageState LimitStage::doWork(WorkingSetID* out) {
    if (returned_ >= limit_) {
        return IS_EOF;
    }
    const StageState state = children_[0]->work(out);
    if (state == ADVANCED) {
        ++returned_;
    }
    return state;
}

void LimitStage::appendStageDetails(BSONObjBuilder& builder) const {
    builder.append("limitAmount", limit_);
}

} // namespace mongo
