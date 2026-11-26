#pragma once

#include <cstddef>
#include <memory>
#include <vector>

#include "mongo/db/exec/plan_stage.h"
#include "mongo/db/query/sort_pattern.h"

namespace mongo {

// MongoDB's default limit on memory used by a blocking sort: 100MB.
inline constexpr std::size_t kMaxBlockingSortMemoryBytes = 100 * 1024 * 1024;

// A blocking, in-memory sort: consumes all input, then returns it in order. Ties keep their
// input order. With `limit` > 0 only the best `limit` results are kept (top-k), which bounds
// memory for sort + limit queries. Exceeding `maxMemoryBytes` fails the query, because
// mini-mongo has no spill-to-disk sorter.
class SortStage : public PlanStage {
public:
    SortStage(OperationContext* opCtx,
              WorkingSet* workingSet,
              std::unique_ptr<PlanStage> child,
              SortPattern pattern,
              std::size_t limit,
              std::size_t maxMemoryBytes = kMaxBlockingSortMemoryBytes);

    bool isEOF() override {
        return sorted_ && position_ == data_.size();
    }

protected:
    StageState doWork(WorkingSetID* out) override;
    void appendPlanDetails(BSONObjBuilder& builder) const override;
    void appendStageDetails(BSONObjBuilder& builder) const override;

private:
    struct Entry {
        BSONObj sortKey;
        WorkingSetID id;
        std::size_t bytes;
    };

    void sortAndTruncate();

    WorkingSet* workingSet_;
    SortPattern pattern_;
    std::size_t limit_;
    std::size_t maxMemoryBytes_;
    std::vector<Entry> data_;
    std::size_t memoryBytes_ = 0;
    std::size_t peakMemoryBytes_ = 0;
    bool sorted_ = false;
    std::size_t position_ = 0;
};

} // namespace mongo
