#include <string>
#include <vector>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"
#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/catalog/create_collection.h"
#include "mongo/db/dbhelpers.h"
#include "mongo/db/exec/collection_scan.h"
#include "mongo/db/exec/limit_skip.h"
#include "mongo/db/exec/sort.h"
#include "mongo/db/matcher/expression_parser.h"
#include "mongo/db/query/get_executor.h"
#include "mongo/db/service_context.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"

using namespace mongo;

namespace {

const NamespaceString kNss("test.c");

struct Fixture {
    ServiceContext service{std::make_unique<EphemeralKVEngine>()};
    std::unique_ptr<OperationContext> opCtx = service.makeOperationContext();

    explicit Fixture(const char* docs = "[{_id: 1, a: 3}, {_id: 2, a: 1}, {_id: 3, a: 2}, {_id: 4, a: 1}]") {
        for (BSONElement doc : fromjson(docs)) {
            uassertStatusOK(Helpers::insert(opCtx.get(), kNss, doc.embeddedObject()));
        }
    }

    const Collection* collection() {
        return CollectionCatalog::get(opCtx.get())->lookupCollectionByNamespace(kNss);
    }

    // Runs a stage tree to completion and renders the results as "id,id,...".
    std::string drain(PlanStage& root, WorkingSet& workingSet) {
        std::string out;
        while (true) {
            WorkingSetID id = kInvalidWorkingSetId;
            const PlanStage::StageState state = root.work(&id);
            if (state == PlanStage::IS_EOF) {
                return out;
            }
            if (state == PlanStage::ADVANCED) {
                WorkingSetMember* member = workingSet.get(id);
                out += (out.empty() ? "" : ",") + member->doc["_id"].toString(false);
                workingSet.free(id);
            }
        }
    }

    std::string find(const char* filter, const char* sort = "{}", long long skip = 0, long long limit = 0,
                     const char* projection = "{}") {
        FindCommandRequest request;
        request.nss = kNss;
        request.filter = fromjson(filter);
        request.sort = fromjson(sort);
        request.projection = fromjson(projection);
        request.skip = skip;
        if (limit > 0) {
            request.limit = limit;
        }
        auto executor = getExecutorFind(opCtx.get(), collection(),
                                        CanonicalQuery::canonicalize(request).getValue());
        std::string out;
        BSONObj doc;
        while (executor->getNext(&doc) == PlanExecutor::ADVANCED) {
            out += (out.empty() ? "" : " ") + doc.toString();
        }
        return out;
    }
};

void testCollectionScanStates() {
    Fixture f;
    WorkingSet workingSet;
    const auto filter = MatchExpressionParser::parse(fromjson("{a: 1}")).getValue();
    CollectionScan scan(f.opCtx.get(), f.collection(), &workingSet, filter.get());

    std::vector<PlanStage::StageState> states;
    while (true) {
        WorkingSetID id = kInvalidWorkingSetId;
        const PlanStage::StageState state = scan.work(&id);
        states.push_back(state);
        if (state == PlanStage::ADVANCED) {
            CHECK_EQ(workingSet.get(id)->state, WorkingSetMember::RID_AND_OBJ);
            workingSet.free(id);
        }
        if (state == PlanStage::IS_EOF) {
            break;
        }
    }
    // One document per work(): non-matching documents cost a NEED_TIME.
    CHECK(states == std::vector<PlanStage::StageState>({PlanStage::NEED_TIME, PlanStage::ADVANCED,
                                                        PlanStage::NEED_TIME, PlanStage::ADVANCED,
                                                        PlanStage::IS_EOF}));
    CHECK(scan.isEOF());
    CHECK_EQ(scan.docsExamined(), 4u);
    CHECK_EQ(scan.getCommonStats().works, 5u);
    CHECK_EQ(scan.getCommonStats().advanced, 2u);
    CHECK_EQ(scan.getCommonStats().needTime, 2u);
    CHECK_EQ(workingSet.size(), 0u);
}

void testReverseScan() {
    Fixture f;
    WorkingSet workingSet;
    CollectionScan scan(f.opCtx.get(), f.collection(), &workingSet, nullptr, false);
    CHECK_EQ(f.drain(scan, workingSet), std::string("4,3,2,1"));
}

void testSkipAndLimit() {
    Fixture f;
    WorkingSet workingSet;
    auto scan = std::make_unique<CollectionScan>(f.opCtx.get(), f.collection(), &workingSet, nullptr);
    auto skip = std::make_unique<SkipStage>(f.opCtx.get(), &workingSet, std::move(scan), 1);
    LimitStage limit(f.opCtx.get(), std::move(skip), 2);
    CHECK_EQ(f.drain(limit, workingSet), std::string("2,3"));
    // The limit stops pulling from its child once satisfied.
    CHECK(!limit.getChildren()[0]->isEOF());
    CHECK_EQ(workingSet.size(), 0u);
}

void testSort() {
    Fixture f;
    CHECK_EQ(f.find("{}", "{a: 1}"), std::string("{ _id: 2, a: 1 } { _id: 4, a: 1 } { _id: 3, a: 2 } { _id: 1, a: 3 }"));
    CHECK_EQ(f.find("{}", "{a: -1, _id: -1}"),
             std::string("{ _id: 1, a: 3 } { _id: 3, a: 2 } { _id: 4, a: 1 } { _id: 2, a: 1 }"));
}

void testSortMixedTypesAndArrays() {
    Fixture f("[{_id: 1, a: 'x'}, {_id: 2, a: [5, 0]}, {_id: 3}, {_id: 4, a: 3}, {_id: 5, a: []}, {_id: 6, a: null}]");
    WorkingSet workingSet;
    auto scan = std::make_unique<CollectionScan>(f.opCtx.get(), f.collection(), &workingSet, nullptr);
    SortStage sort(f.opCtx.get(), &workingSet, std::move(scan), SortPattern::parse(fromjson("{a: 1}")).getValue(), 0);
    // [] (undefined) < missing = null < 0 (from [5, 0]) < 3 < "x"; ties keep input order.
    CHECK_EQ(f.drain(sort, workingSet), std::string("5,3,6,2,4,1"));

    WorkingSet descendingSet;
    auto scan2 = std::make_unique<CollectionScan>(f.opCtx.get(), f.collection(), &descendingSet, nullptr);
    SortStage descending(f.opCtx.get(), &descendingSet, std::move(scan2),
                         SortPattern::parse(fromjson("{a: -1}")).getValue(), 0);
    // [5, 0] sorts by its largest element when descending.
    CHECK_EQ(f.drain(descending, descendingSet), std::string("1,2,4,3,6,5"));
}

void testTopKSort() {
    std::string docs = "[";
    for (int i = 0; i < 100; ++i) {
        docs += (i ? "," : "") + std::string("{_id: ") + std::to_string(i) + ", a: " + std::to_string((i * 37) % 100) + "}";
    }
    docs += "]";
    Fixture f(docs.c_str());
    WorkingSet workingSet;
    auto scan = std::make_unique<CollectionScan>(f.opCtx.get(), f.collection(), &workingSet, nullptr);
    SortStage sort(f.opCtx.get(), &workingSet, std::move(scan), SortPattern::parse(fromjson("{a: 1}")).getValue(), 3);
    // a = 0, 1, 2 for _id = 0, 73, 46.
    CHECK_EQ(f.drain(sort, workingSet), std::string("0,73,46"));
    // Members dropped by the top-k pruning were returned to the working set.
    CHECK_EQ(workingSet.size(), 0u);
}

void testSortMemoryLimit() {
    Fixture f;
    WorkingSet workingSet;
    auto scan = std::make_unique<CollectionScan>(f.opCtx.get(), f.collection(), &workingSet, nullptr);
    SortStage sort(f.opCtx.get(), &workingSet, std::move(scan), SortPattern::parse(fromjson("{a: 1}")).getValue(), 0, 50);
    CHECK_THROWS_CODE(f.drain(sort, workingSet), ErrorCodes::QueryExceededMemoryLimitNoDiskUseAllowed);
}

void testFullPlans() {
    Fixture f;
    CHECK_EQ(f.find("{a: {$lte: 2}}", "{a: -1}", 0, 0, "{_id: 1}"), std::string("{ _id: 3 } { _id: 2 } { _id: 4 }"));
    CHECK_EQ(f.find("{}", "{a: 1}", 1, 2), std::string("{ _id: 4, a: 1 } { _id: 3, a: 2 }"));
    CHECK_EQ(f.find("{}", "{}", 3, 5), std::string("{ _id: 4, a: 1 }"));
    CHECK_EQ(f.find("{a: 99}"), std::string());
}

void testMissingCollectionIsEOF() {
    Fixture f("[]");
    FindCommandRequest request;
    request.nss = NamespaceString("test.nothere");
    auto executor = getExecutorFind(f.opCtx.get(), nullptr, CanonicalQuery::canonicalize(request).getValue());
    BSONObj doc;
    CHECK_EQ(executor->getNext(&doc), PlanExecutor::IS_EOF);
    CHECK_EQ(std::string(executor->getRootStage()->stageType()), std::string("EOF"));
}

void testExplain() {
    Fixture f;
    FindCommandRequest request;
    request.nss = kNss;
    request.filter = fromjson("{a: 1}");
    request.sort = fromjson("{_id: -1}");
    request.limit = 1;
    request.projection = fromjson("{_id: 1}");
    // Force a collection scan; otherwise the _id index would provide the sort.
    request.hint = fromjson("{$natural: 1}");
    auto executor = getExecutorFind(f.opCtx.get(), f.collection(), CanonicalQuery::canonicalize(request).getValue());
    BSONObj doc;
    while (executor->getNext(&doc) == PlanExecutor::ADVANCED) {
    }
    // Every NEED_TIME of a child surfaces as a NEED_TIME of its parent, so works add up the tree.
    CHECK_EQ(executor->explain().toString(),
             std::string("{ stage: \"PROJECTION\", transformBy: { _id: 1 }, nReturned: 1, works: 7, needTime: 5, isEOF: true, "
                         "inputStage: { stage: \"LIMIT\", limitAmount: 1, nReturned: 1, works: 7, needTime: 5, isEOF: true, "
                         "inputStage: { stage: \"SORT\", sortPattern: { _id: -1 }, limitAmount: 1, peakMemoryBytes: 64, "
                         "nReturned: 1, works: 6, needTime: 5, isEOF: false, "
                         "inputStage: { stage: \"COLLSCAN\", filter: { a: { $eq: 1 } }, direction: \"forward\", "
                         "docsExamined: 4, nReturned: 2, works: 5, needTime: 2, isEOF: true } } } }"));
}

void testRestoreAfterDropKillsPlan() {
    Fixture f;
    FindCommandRequest request;
    request.nss = kNss;
    auto executor = getExecutorFind(f.opCtx.get(), f.collection(), CanonicalQuery::canonicalize(request).getValue());
    BSONObj doc;
    CHECK_EQ(executor->getNext(&doc), PlanExecutor::ADVANCED);
    executor->saveState();
    executor->restoreState();
    CHECK_EQ(executor->getNext(&doc), PlanExecutor::ADVANCED);

    executor->saveState();
    CHECK(dropCollection(f.opCtx.get(), kNss).isOK());
    // Recreating the collection under the same name does not revive the plan.
    CHECK(createCollection(f.opCtx.get(), kNss).isOK());
    CHECK_THROWS_CODE(executor->restoreState(), ErrorCodes::QueryPlanKilled);
}

} // namespace

int main() {
    testCollectionScanStates();
    testReverseScan();
    testSkipAndLimit();
    testSort();
    testSortMixedTypesAndArrays();
    testTopKSort();
    testSortMemoryLimit();
    testFullPlans();
    testMissingCollectionIsEOF();
    testExplain();
    testRestoreAfterDropKillsPlan();
    return testing::report("plan_stages");
}
