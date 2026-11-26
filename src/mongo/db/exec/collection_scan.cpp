#include "mongo/db/exec/collection_scan.h"

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/util/assert_util.h"

namespace mongo {

CollectionScan::CollectionScan(OperationContext* opCtx,
                               const Collection* collection,
                               WorkingSet* workingSet,
                               const MatchExpression* filter,
                               bool forward)
    : PlanStage("COLLSCAN", opCtx),
      collection_(collection),
      nss_(collection->ns()),
      collectionUuid_(collection->uuid()),
      workingSet_(workingSet),
      filter_(filter),
      forward_(forward) {}

PlanStage::StageState CollectionScan::doWork(WorkingSetID* out) {
    if (exhausted_) {
        return IS_EOF;
    }
    if (!cursor_) {
        cursor_ = collection_->getCursor(opCtx(), forward_);
    }
    const auto record = cursor_->next();
    if (!record) {
        exhausted_ = true;
        return IS_EOF;
    }
    ++docsExamined_;
    BSONObj doc = record->data.toBson();
    // One document per work() call: a non-matching document costs a NEED_TIME, which keeps every
    // call short no matter how selective the filter is.
    if (filter_ && !filter_->matchesBSON(doc)) {
        return NEED_TIME;
    }
    const WorkingSetID id = workingSet_->allocate();
    WorkingSetMember* member = workingSet_->get(id);
    member->state = WorkingSetMember::RID_AND_OBJ;
    member->recordId = record->id;
    member->doc = std::move(doc);
    *out = id;
    return ADVANCED;
}

void CollectionScan::doSaveState() {
    if (cursor_) {
        cursor_->save();
    }
}

void CollectionScan::doRestoreState() {
    // The Collection may have been destroyed meanwhile, so look it up again by name and check
    // that it is the same incarnation before touching it.
    const Collection* current = CollectionCatalog::get(opCtx())->lookupCollectionByNamespace(nss_);
    uassert(ErrorCodes::QueryPlanKilled,
            "collection dropped. UUID " + std::to_string(collectionUuid_) + ", ns " + nss_.ns(),
            current && current->uuid() == collectionUuid_);
    collection_ = current;
    if (cursor_) {
        uassert(ErrorCodes::QueryPlanKilled, "could not restore collection scan cursor", cursor_->restore());
    }
}

void CollectionScan::appendPlanDetails(BSONObjBuilder& builder) const {
    if (filter_) {
        builder.append("filter", filter_->serialize());
    }
    builder.append("direction", forward_ ? "forward" : "backward");
}

void CollectionScan::appendStageDetails(BSONObjBuilder& builder) const {
    builder.append("docsExamined", static_cast<long long>(docsExamined_));
}

} // namespace mongo
