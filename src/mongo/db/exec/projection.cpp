#include "mongo/db/exec/projection.h"

#include "mongo/bson/bsonobjbuilder.h"

namespace mongo {

PlanStage::StageState ProjectionStage::doWork(WorkingSetID* out) {
    const StageState state = children_[0]->work(out);
    if (state != ADVANCED) {
        return state;
    }
    WorkingSetMember* member = workingSet_->get(*out);
    member->doc = projection_.apply(member->doc);
    // The result no longer corresponds to a stored document.
    member->state = WorkingSetMember::OWNED_OBJ;
    return ADVANCED;
}

void ProjectionStage::appendStageDetails(BSONObjBuilder& builder) const {
    builder.append("transformBy", spec_);
}

} // namespace mongo
