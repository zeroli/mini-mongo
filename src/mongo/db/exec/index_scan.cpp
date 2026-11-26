#include "mongo/db/exec/index_scan.h"

#include <algorithm>

#include "mongo/bson/bsonmisc.h"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/storage/key_string.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

const BSONElement& minKeyElement() {
    static const BSONObj obj = BSON("" << MINKEY);
    static const BSONElement element = obj.firstElement();
    return element;
}

const BSONElement& maxKeyElement() {
    static const BSONObj obj = BSON("" << MAXKEY);
    static const BSONElement element = obj.firstElement();
    return element;
}

} // namespace

IndexScan::IndexScan(OperationContext* opCtx,
                     const Collection* collection,
                     WorkingSet* workingSet,
                     IndexScanParams params)
    : PlanStage("IXSCAN", opCtx),
      collection_(collection),
      nss_(collection->ns()),
      collectionUuid_(collection->uuid()),
      workingSet_(workingSet),
      params_(std::move(params)),
      indexName_(params_.index->descriptor()->indexName()),
      indexIdent_(params_.index->accessMethod()->getSortedDataInterface()->ident()),
      keyPattern_(params_.index->descriptor()->keyPattern()),
      dedup_(params_.index->isMultikey()) {
    for (const BSONElement& field : keyPattern_) {
        fieldDirections_.push_back(field.numberDouble() < 0 ? -1 : 1);
    }
    const std::vector<Interval>& first = params_.bounds.fields.front().intervals;
    if (params_.direction > 0) {
        scanIntervals_ = first;
    } else {
        for (auto it = first.rbegin(); it != first.rend(); ++it) {
            scanIntervals_.push_back(it->reversed());
        }
    }
}

// A KeyString that the cursor's seek() turns into "the first entry of this interval": the
// other fields are padded with the extreme value that sorts first (inclusive start) or last
// (exclusive start) in scan order.
std::string IndexScan::seekKeyForInterval(const Interval& interval) const {
    const bool forward = params_.direction > 0;
    key_string::Builder builder(params_.index->descriptor()->ordering());
    builder.appendBSONElement(interval.start);
    for (std::size_t i = 1; i < fieldDirections_.size(); ++i) {
        const bool minKeyFirst = (fieldDirections_[i] > 0) == forward;
        const bool padWithFirst = interval.startInclusive;
        builder.appendBSONElement(minKeyFirst == padWithFirst ? minKeyElement() : maxKeyElement());
    }
    using key_string::Discriminator;
    builder.appendDiscriminator(interval.startInclusive == forward ? Discriminator::kExclusiveBefore
                                                                   : Discriminator::kExclusiveAfter);
    return builder.getBuffer();
}

bool IndexScan::pastEndOfInterval(const BSONElement& value, const Interval& interval) const {
    const int order = fieldDirections_[0] * params_.direction * value.woCompare(interval.end, false);
    return order > 0 || (order == 0 && !interval.endInclusive);
}

bool IndexScan::withinBounds(const BSONObj& key) const {
    std::size_t field = 0;
    for (const BSONElement& value : key) {
        // The first field is kept in bounds by seeking and pastEndOfInterval().
        if (field > 0) {
            const auto& intervals = params_.bounds.fields[field].intervals;
            const int direction = fieldDirections_[field];
            if (std::none_of(intervals.begin(), intervals.end(), [&](const Interval& interval) {
                    return intervalContains(interval, value, direction);
                })) {
                return false;
            }
        }
        ++field;
    }
    return true;
}

PlanStage::StageState IndexScan::doWork(WorkingSetID* out) {
    if (exhausted_) {
        return IS_EOF;
    }
    if (!cursor_) {
        cursor_ = params_.index->accessMethod()->getSortedDataInterface()->newCursor(opCtx(), params_.direction > 0);
    }
    std::optional<IndexKeyEntry> entry;
    if (needSeek_) {
        if (intervalIndex_ >= scanIntervals_.size()) {
            exhausted_ = true;
            return IS_EOF;
        }
        entry = cursor_->seek(seekKeyForInterval(scanIntervals_[intervalIndex_]));
        needSeek_ = false;
    } else {
        entry = cursor_->next();
    }
    if (!entry) {
        exhausted_ = true;
        return IS_EOF;
    }
    ++keysExamined_;
    if (pastEndOfInterval(entry->key.firstElement(), scanIntervals_[intervalIndex_])) {
        ++intervalIndex_;
        needSeek_ = true;
        return NEED_TIME;
    }
    if (!withinBounds(entry->key)) {
        return NEED_TIME;
    }
    if (dedup_ && !returned_.insert(entry->loc).second) {
        ++dupsDropped_;
        return NEED_TIME;
    }
    const WorkingSetID id = workingSet_->allocate();
    WorkingSetMember* member = workingSet_->get(id);
    member->state = WorkingSetMember::RID_AND_IDX;
    member->recordId = entry->loc;
    member->keyData.push_back(IndexKeyDatum{keyPattern_, entry->key});
    *out = id;
    return ADVANCED;
}

void IndexScan::doSaveState() {
    if (cursor_) {
        cursor_->save();
    }
}

void IndexScan::doRestoreState() {
    const Collection* current = CollectionCatalog::get(opCtx())->lookupCollectionByNamespace(nss_);
    uassert(ErrorCodes::QueryPlanKilled,
            "collection dropped. UUID " + std::to_string(collectionUuid_) + ", ns " + nss_.ns(),
            current && current->uuid() == collectionUuid_);
    collection_ = current;
    // The ident is never reused, so it tells a dropped-and-recreated index apart.
    const IndexCatalogEntry* index = current->getIndexCatalog()->findIndexByName(indexName_);
    uassert(ErrorCodes::QueryPlanKilled,
            "index '" + indexName_ + "' dropped",
            index && index->accessMethod()->getSortedDataInterface()->ident() == indexIdent_);
    params_.index = index;
    if (cursor_) {
        uassert(ErrorCodes::QueryPlanKilled, "could not restore index scan cursor", cursor_->restore());
    }
}

void IndexScan::appendPlanDetails(BSONObjBuilder& builder) const {
    builder.append("keyPattern", keyPattern_);
    builder.append("indexName", indexName_);
    builder.append("isMultiKey", dedup_);
    builder.append("direction", params_.direction > 0 ? "forward" : "backward");
    builder.append("indexBounds", params_.bounds.toBSON());
}

void IndexScan::appendStageDetails(BSONObjBuilder& builder) const {
    builder.append("keysExamined", static_cast<long long>(keysExamined_));
    builder.append("dupsDropped", static_cast<long long>(dupsDropped_));
}

} // namespace mongo
