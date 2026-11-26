#include "mongo/db/exec/idhack.h"

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/util/assert_util.h"

namespace mongo {

IDHackStage::IDHackStage(OperationContext* opCtx,
                         const Collection* collection,
                         WorkingSet* workingSet,
                         const BSONObj& filter)
    : PlanStage("IDHACK", opCtx),
      collection_(collection),
      nss_(collection->ns()),
      collectionUuid_(collection->uuid()),
      workingSet_(workingSet),
      filter_(filter.getOwned()) {}

bool IDHackStage::supportsQuery(const BSONObj& filter) {
    if (filter.nFields() != 1) {
        return false;
    }
    const BSONElement id = filter.firstElement();
    if (id.fieldNameStringData() != "_id") {
        return false;
    }
    switch (id.type()) {
        case Array:
        case RegEx:
            // Arrays and regexes mean something other than "equal to this value" in a query.
            return false;
        case Object: {
            const BSONObj value = id.embeddedObject();
            return value.isEmpty() || value.firstElement().fieldNameStringData().substr(0, 1) != "$";
        }
        default:
            return true;
    }
}

PlanStage::StageState IDHackStage::doWork(WorkingSetID* out) {
    if (done_) {
        return IS_EOF;
    }
    done_ = true;
    ++keysExamined_;
    const auto recordId = collection_->findRecordIdById(opCtx(), filter_.firstElement());
    if (!recordId) {
        return IS_EOF;
    }
    ++docsExamined_;
    const WorkingSetID id = workingSet_->allocate();
    WorkingSetMember* member = workingSet_->get(id);
    member->state = WorkingSetMember::RID_AND_OBJ;
    member->recordId = *recordId;
    member->doc = collection_->docFor(opCtx(), *recordId);
    *out = id;
    return ADVANCED;
}

void IDHackStage::doRestoreState() {
    const Collection* current = CollectionCatalog::get(opCtx())->lookupCollectionByNamespace(nss_);
    uassert(ErrorCodes::QueryPlanKilled,
            "collection dropped. UUID " + std::to_string(collectionUuid_) + ", ns " + nss_.ns(),
            current && current->uuid() == collectionUuid_);
    collection_ = current;
}

void IDHackStage::appendStageDetails(BSONObjBuilder& builder) const {
    builder.append("keysExamined", static_cast<long long>(keysExamined_));
    builder.append("docsExamined", static_cast<long long>(docsExamined_));
}

} // namespace mongo
