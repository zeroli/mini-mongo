#include "mongo/db/exec/fetch.h"

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/util/assert_util.h"

namespace mongo {

FetchStage::FetchStage(OperationContext* opCtx,
                       WorkingSet* workingSet,
                       std::unique_ptr<PlanStage> child,
                       const Collection* collection,
                       std::vector<const MatchExpression*> filters)
    : PlanStage("FETCH", opCtx),
      workingSet_(workingSet),
      collection_(collection),
      nss_(collection->ns()),
      collectionUuid_(collection->uuid()),
      filters_(std::move(filters)) {
    children_.push_back(std::move(child));
}

PlanStage::StageState FetchStage::doWork(WorkingSetID* out) {
    WorkingSetID id = kInvalidWorkingSetId;
    const StageState state = children_[0]->work(&id);
    if (state != ADVANCED) {
        return state;
    }
    WorkingSetMember* member = workingSet_->get(id);
    if (member->state == WorkingSetMember::RID_AND_IDX) {
        RecordData data;
        // The document may have been deleted since its key was read.
        if (!collection_->getRecordStore()->findRecord(opCtx(), member->recordId, &data)) {
            workingSet_->free(id);
            return NEED_TIME;
        }
        ++docsExamined_;
        member->doc = data.toBson();
        member->keyData.clear();
        member->state = WorkingSetMember::RID_AND_OBJ;
    }
    for (const MatchExpression* filter : filters_) {
        if (!filter->matchesBSON(member->doc)) {
            workingSet_->free(id);
            return NEED_TIME;
        }
    }
    *out = id;
    return ADVANCED;
}

void FetchStage::doRestoreState() {
    const Collection* current = CollectionCatalog::get(opCtx())->lookupCollectionByNamespace(nss_);
    uassert(ErrorCodes::QueryPlanKilled,
            "collection dropped. UUID " + std::to_string(collectionUuid_) + ", ns " + nss_.ns(),
            current && current->uuid() == collectionUuid_);
    collection_ = current;
}

void FetchStage::appendPlanDetails(BSONObjBuilder& builder) const {
    if (filters_.size() == 1) {
        builder.append("filter", filters_.front()->serialize());
    } else if (filters_.size() > 1) {
        BSONObjBuilder filter(builder.subobjStart("filter"));
        BSONArrayBuilder conjuncts(filter.subarrayStart("$and"));
        for (const MatchExpression* expr : filters_) {
            conjuncts.append(expr->serialize());
        }
        conjuncts.done();
        filter.done();
    }
}

void FetchStage::appendStageDetails(BSONObjBuilder& builder) const {
    builder.append("docsExamined", static_cast<long long>(docsExamined_));
}

} // namespace mongo
