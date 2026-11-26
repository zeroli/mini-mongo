#pragma once

#include <memory>

#include "mongo/db/catalog/collection.h"
#include "mongo/db/exec/plan_stage.h"
#include "mongo/db/matcher/expression.h"
#include "mongo/db/storage/record_store.h"

namespace mongo {

// Reads every document of a collection in RecordId order (or reverse), returning those that
// pass `filter`. The leaf of every plan that has no usable index.
class CollectionScan : public PlanStage {
public:
    // `filter` may be null and must outlive the stage.
    CollectionScan(OperationContext* opCtx,
                   const Collection* collection,
                   WorkingSet* workingSet,
                   const MatchExpression* filter,
                   bool forward = true);

    bool isEOF() override {
        return exhausted_;
    }

    std::size_t docsExamined() const {
        return docsExamined_;
    }

protected:
    StageState doWork(WorkingSetID* out) override;
    void doSaveState() override;

    // Fails with QueryPlanKilled if the collection was dropped (or dropped and recreated).
    void doRestoreState() override;

    void appendPlanDetails(BSONObjBuilder& builder) const override;
    void appendStageDetails(BSONObjBuilder& builder) const override;

private:
    const Collection* collection_;
    NamespaceString nss_;
    long long collectionUuid_;
    WorkingSet* workingSet_;
    const MatchExpression* filter_;
    bool forward_;
    std::unique_ptr<SeekableRecordCursor> cursor_;
    bool exhausted_ = false;
    std::size_t docsExamined_ = 0;
};

} // namespace mongo
