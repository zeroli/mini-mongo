#pragma once

#include <set>
#include <string>

#include "mongo/db/catalog/collection.h"
#include "mongo/db/exec/plan_stage.h"
#include "mongo/db/query/index_bounds.h"

namespace mongo {

struct IndexScanParams {
    const IndexCatalogEntry* index = nullptr;
    IndexBounds bounds;
    int direction = 1;  // 1 walks the index in key order, -1 backwards.
};

// IXSCAN: walks the index entries within the bounds and outputs RID_AND_IDX members, the index
// key plus the RecordId. It does not read documents; FETCH does.
//
// For each interval of the first field it seeks to the interval's start and reads until the
// first field passes the interval's end. Keys whose other fields fall outside their bounds are
// skipped one by one; MongoDB's IndexBoundsChecker would instead seek past them.
// On a multikey index one document has several keys, so RecordIds are de-duplicated.
class IndexScan : public PlanStage {
public:
    IndexScan(OperationContext* opCtx, const Collection* collection, WorkingSet* workingSet, IndexScanParams params);

    bool isEOF() override {
        return exhausted_;
    }

protected:
    StageState doWork(WorkingSetID* out) override;
    void doSaveState() override;
    void doRestoreState() override;
    void appendPlanDetails(BSONObjBuilder& builder) const override;
    void appendStageDetails(BSONObjBuilder& builder) const override;

private:
    std::string seekKeyForInterval(const Interval& interval) const;
    bool pastEndOfInterval(const BSONElement& value, const Interval& interval) const;
    bool withinBounds(const BSONObj& key) const;

    const Collection* collection_;
    NamespaceString nss_;
    long long collectionUuid_;
    WorkingSet* workingSet_;
    IndexScanParams params_;
    std::string indexName_;
    std::string indexIdent_;
    BSONObj keyPattern_;
    std::vector<int> fieldDirections_;
    // The first field's intervals in the order this scan visits them.
    std::vector<Interval> scanIntervals_;
    bool dedup_;

    std::unique_ptr<SortedDataInterface::Cursor> cursor_;
    std::size_t intervalIndex_ = 0;
    bool needSeek_ = true;
    bool exhausted_ = false;
    std::set<RecordId> returned_;
    std::size_t keysExamined_ = 0;
    std::size_t dupsDropped_ = 0;
};

} // namespace mongo
