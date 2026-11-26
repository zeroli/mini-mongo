#pragma once

#include <vector>

#include "mongo/db/catalog/collection.h"
#include "mongo/db/exec/plan_stage.h"
#include "mongo/db/matcher/expression.h"

namespace mongo {

// FETCH: reads the document of each RID_AND_IDX member coming from an index scan and applies
// the predicates the index bounds could not answer exactly.
class FetchStage : public PlanStage {
public:
    FetchStage(OperationContext* opCtx,
               WorkingSet* workingSet,
               std::unique_ptr<PlanStage> child,
               const Collection* collection,
               std::vector<const MatchExpression*> filters);

    bool isEOF() override {
        return children_[0]->isEOF();
    }

protected:
    StageState doWork(WorkingSetID* out) override;
    void doRestoreState() override;
    void appendPlanDetails(BSONObjBuilder& builder) const override;
    void appendStageDetails(BSONObjBuilder& builder) const override;

private:
    WorkingSet* workingSet_;
    const Collection* collection_;
    NamespaceString nss_;
    long long collectionUuid_;
    std::vector<const MatchExpression*> filters_;
    std::size_t docsExamined_ = 0;
};

} // namespace mongo
