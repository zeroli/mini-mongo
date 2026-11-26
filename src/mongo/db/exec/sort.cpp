#include "mongo/db/exec/sort.h"

#include <algorithm>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/util/assert_util.h"

namespace mongo {

SortStage::SortStage(OperationContext* opCtx,
                     WorkingSet* workingSet,
                     std::unique_ptr<PlanStage> child,
                     SortPattern pattern,
                     std::size_t limit,
                     std::size_t maxMemoryBytes)
    : PlanStage("SORT", opCtx),
      workingSet_(workingSet),
      pattern_(std::move(pattern)),
      limit_(limit),
      maxMemoryBytes_(maxMemoryBytes) {
    children_.push_back(std::move(child));
}

void SortStage::sortAndTruncate() {
    std::stable_sort(data_.begin(), data_.end(), [this](const Entry& left, const Entry& right) {
        return pattern_.compareSortKeys(left.sortKey, right.sortKey) < 0;
    });
    if (limit_ > 0 && data_.size() > limit_) {
        for (std::size_t i = limit_; i < data_.size(); ++i) {
            memoryBytes_ -= data_[i].bytes;
            workingSet_->free(data_[i].id);
        }
        data_.resize(limit_);
    }
}

PlanStage::StageState SortStage::doWork(WorkingSetID* out) {
    if (sorted_) {
        if (position_ == data_.size()) {
            return IS_EOF;
        }
        *out = data_[position_++].id;
        return ADVANCED;
    }

    WorkingSetID id = kInvalidWorkingSetId;
    const StageState state = children_[0]->work(&id);
    if (state == IS_EOF) {
        sortAndTruncate();
        sorted_ = true;
        return NEED_TIME;
    }
    if (state != ADVANCED) {
        return state;
    }

    const BSONObj& doc = workingSet_->get(id)->doc;
    BSONObj sortKey = pattern_.computeSortKey(doc);
    const std::size_t bytes = static_cast<std::size_t>(doc.objsize() + sortKey.objsize());
    memoryBytes_ += bytes;
    peakMemoryBytes_ = std::max(peakMemoryBytes_, memoryBytes_);
    uassert(ErrorCodes::QueryExceededMemoryLimitNoDiskUseAllowed,
            "Sort exceeded memory limit of " + std::to_string(maxMemoryBytes_) +
                " bytes, but did not opt in to external sorting.",
            memoryBytes_ <= maxMemoryBytes_);
    data_.push_back(Entry{std::move(sortKey), id, bytes});

    // Top-k: once twice the limit is buffered, drop everything that cannot be in the result.
    if (limit_ > 0 && data_.size() >= 2 * limit_) {
        sortAndTruncate();
    }
    return NEED_TIME;
}

void SortStage::appendPlanDetails(BSONObjBuilder& builder) const {
    builder.append("sortPattern", pattern_.spec());
    if (limit_ > 0) {
        builder.append("limitAmount", static_cast<long long>(limit_));
    }
}

void SortStage::appendStageDetails(BSONObjBuilder& builder) const {
    builder.append("peakMemoryBytes", static_cast<long long>(peakMemoryBytes_));
}

} // namespace mongo
