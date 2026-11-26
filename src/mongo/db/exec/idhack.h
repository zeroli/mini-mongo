#pragma once

#include "mongo/bson/bsonobj.h"
#include "mongo/db/catalog/collection.h"
#include "mongo/db/exec/plan_stage.h"

namespace mongo {

// Answers {_id: <value>} with one lookup in the _id index instead of a collection scan. MongoDB
// recognizes this shape before running the query planner at all, because it is so common.
class IDHackStage : public PlanStage {
public:
    // `filter` must satisfy supportsQuery().
    IDHackStage(OperationContext* opCtx, const Collection* collection, WorkingSet* workingSet, const BSONObj& filter);

    // True for a filter that is a single equality on _id, e.g. {_id: 5} or {_id: {a: 1}}, but not
    // {_id: {$gt: 5}} or {_id: /x/}.
    static bool supportsQuery(const BSONObj& filter);

    bool isEOF() override {
        return done_;
    }

protected:
    StageState doWork(WorkingSetID* out) override;
    void doRestoreState() override;
    void appendStageDetails(BSONObjBuilder& builder) const override;

private:
    const Collection* collection_;
    NamespaceString nss_;
    long long collectionUuid_;
    WorkingSet* workingSet_;
    BSONObj filter_;
    bool done_ = false;
    std::size_t keysExamined_ = 0;
    std::size_t docsExamined_ = 0;
};

} // namespace mongo
