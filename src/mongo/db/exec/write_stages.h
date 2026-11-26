#pragma once

#include <memory>
#include <set>

#include "mongo/db/catalog/collection.h"
#include "mongo/db/exec/plan_stage.h"
#include "mongo/db/matcher/expression.h"
#include "mongo/db/update/update_driver.h"

namespace mongo {

// Applies an update to each document its child returns, each in its own WriteUnitOfWork.
// Produces no results; the counters are the outcome. Stops after the first match unless `multi`.
class UpdateStage : public PlanStage {
public:
    UpdateStage(OperationContext* opCtx,
                WorkingSet* workingSet,
                std::unique_ptr<PlanStage> child,
                Collection* collection,
                const UpdateDriver* driver,
                const MatchExpression* query,
                bool multi);

    bool isEOF() override {
        return done_ || children_[0]->isEOF();
    }

    long long numMatched() const {
        return numMatched_;
    }

    long long numModified() const {
        return numModified_;
    }

protected:
    StageState doWork(WorkingSetID* out) override;
    void appendStageDetails(BSONObjBuilder& builder) const override;

private:
    WorkingSet* workingSet_;
    Collection* collection_;
    const UpdateDriver* driver_;
    const MatchExpression* query_;
    bool multi_;
    bool done_ = false;
    long long numMatched_ = 0;
    long long numModified_ = 0;
    // Guards against updating a document twice if it is seen again after it changed (the
    // "Halloween problem"); matters once index scans can return moved index keys (Step 10).
    std::set<RecordId> updatedRecords_;
};

// Deletes each document its child returns; stops after the first unless `multi`.
class DeleteStage : public PlanStage {
public:
    DeleteStage(OperationContext* opCtx,
                WorkingSet* workingSet,
                std::unique_ptr<PlanStage> child,
                Collection* collection,
                bool multi);

    bool isEOF() override {
        return done_ || children_[0]->isEOF();
    }

    long long numDeleted() const {
        return numDeleted_;
    }

protected:
    StageState doWork(WorkingSetID* out) override;
    void appendStageDetails(BSONObjBuilder& builder) const override;

private:
    WorkingSet* workingSet_;
    Collection* collection_;
    bool multi_;
    bool done_ = false;
    long long numDeleted_ = 0;
};

} // namespace mongo
