#include "mongo/db/exec/write_stages.h"

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/matcher/match_details.h"
#include "mongo/db/storage/write_unit_of_work.h"
#include "mongo/util/assert_util.h"

namespace mongo {

UpdateStage::UpdateStage(OperationContext* opCtx,
                         WorkingSet* workingSet,
                         std::unique_ptr<PlanStage> child,
                         Collection* collection,
                         const UpdateDriver* driver,
                         const MatchExpression* query,
                         bool multi)
    : PlanStage("UPDATE", opCtx),
      workingSet_(workingSet),
      collection_(collection),
      driver_(driver),
      query_(query),
      multi_(multi) {
    children_.push_back(std::move(child));
}

PlanStage::StageState UpdateStage::doWork(WorkingSetID*) {
    if (done_) {
        return IS_EOF;
    }
    WorkingSetID id = kInvalidWorkingSetId;
    const StageState state = children_[0]->work(&id);
    if (state == IS_EOF) {
        done_ = true;
        return IS_EOF;
    }
    if (state != ADVANCED) {
        return state;
    }

    WorkingSetMember* member = workingSet_->get(id);
    const RecordId recordId = member->recordId;
    const BSONObj oldDoc = member->doc;
    workingSet_->free(id);
    if (updatedRecords_.count(recordId) > 0) {
        return NEED_TIME;
    }
    ++numMatched_;

    // The positional "$" needs to know which array element the query matched.
    std::string matchedField;
    if (driver_->needsMatchDetails()) {
        MatchDetails details;
        details.requestElemMatchKey();
        query_->matchesBSON(oldDoc, &details);
        if (details.hasElemMatchKey()) {
            matchedField = details.elemMatchKey();
        }
    }

    const BSONObj newDoc = uassertStatusOK(driver_->apply(oldDoc, matchedField, false));
    // An update that changes nothing is not a write: nModified counts real changes only.
    if (!newDoc.binaryEqual(oldDoc)) {
        WriteUnitOfWork wuow(opCtx());
        uassertStatusOK(collection_->updateDocument(opCtx(), recordId, newDoc));
        wuow.commit();
        ++numModified_;
        updatedRecords_.insert(recordId);
    }
    if (!multi_) {
        done_ = true;
    }
    return NEED_TIME;
}

void UpdateStage::appendStageDetails(BSONObjBuilder& builder) const {
    builder.append("nMatched", numMatched_);
    builder.append("nModified", numModified_);
}

DeleteStage::DeleteStage(OperationContext* opCtx,
                         WorkingSet* workingSet,
                         std::unique_ptr<PlanStage> child,
                         Collection* collection,
                         bool multi)
    : PlanStage("DELETE", opCtx), workingSet_(workingSet), collection_(collection), multi_(multi) {
    children_.push_back(std::move(child));
}

PlanStage::StageState DeleteStage::doWork(WorkingSetID*) {
    if (done_) {
        return IS_EOF;
    }
    WorkingSetID id = kInvalidWorkingSetId;
    const StageState state = children_[0]->work(&id);
    if (state == IS_EOF) {
        done_ = true;
        return IS_EOF;
    }
    if (state != ADVANCED) {
        return state;
    }
    const RecordId recordId = workingSet_->get(id)->recordId;
    workingSet_->free(id);
    {
        WriteUnitOfWork wuow(opCtx());
        collection_->deleteDocument(opCtx(), recordId);
        wuow.commit();
    }
    ++numDeleted_;
    if (!multi_) {
        done_ = true;
    }
    return NEED_TIME;
}

void DeleteStage::appendStageDetails(BSONObjBuilder& builder) const {
    builder.append("nWouldDelete", numDeleted_);
}

} // namespace mongo
