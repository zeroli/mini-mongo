#include <string>
#include <vector>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"
#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/catalog/create_indexes.h"
#include "mongo/db/dbhelpers.h"
#include "mongo/db/matcher/expression_parser.h"
#include "mongo/db/ops/write_ops.h"
#include "mongo/db/query/find.h"
#include "mongo/db/query/get_executor.h"
#include "mongo/db/query/query_planner.h"
#include "mongo/db/service_context.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"

using namespace mongo;

namespace {

const NamespaceString kNss("test.c");

struct Fixture {
    ServiceContext service{std::make_unique<EphemeralKVEngine>()};
    std::unique_ptr<OperationContext> opCtx = service.makeOperationContext();

    OperationContext* op() {
        return opCtx.get();
    }

    void insert(const char* docs) {
        for (BSONElement doc : fromjson(docs)) {
            uassertStatusOK(Helpers::insert(op(), kNss, doc.embeddedObject()));
        }
    }

    void index(const char* keyPattern, const char* options = "{}") {
        BSONObjBuilder spec;
        const BSONObj keys = fromjson(keyPattern);
        spec.append("key", keys);
        spec.append("name", IndexDescriptor::makeIndexName(keys));
        for (const BSONElement& option : fromjson(options)) {
            spec.append(option);
        }
        uassertStatusOK(createIndexes(op(), kNss, {spec.obj()}));
    }

    const Collection* collection() {
        return CollectionCatalog::get(op())->lookupCollectionByNamespace(kNss);
    }

    // The candidate plans, e.g. "IXSCAN { a: 1 } a:[(2, inf]] residual:{ a: { $lt: 6 } } | COLLSCAN".
    std::string plans(const char* filter, const char* sort = "{}", const char* hint = "{}") {
        auto parsed = MatchExpressionParser::parse(fromjson(filter)).getValue();
        QueryPlannerParams params;
        params.indexes = collection()->getIndexCatalog()->getEntries();
        params.hint = fromjson(hint);
        auto solutions = QueryPlanner::plan(parsed.get(), fromjson(sort), params);
        if (!solutions.isOK()) {
            return solutions.getStatus().toString();
        }
        std::string out;
        for (const QuerySolution& solution : solutions.getValue()) {
            out += out.empty() ? "" : " | ";
            out += solution.summary();
            if (solution.index) {
                for (const OrderedIntervalList& field : solution.bounds.fields) {
                    out += " " + field.name + ":[";
                    for (std::size_t i = 0; i < field.intervals.size(); ++i) {
                        out += (i ? " " : "") + field.intervals[i].toString();
                    }
                    out += "]";
                }
                if (solution.direction < 0) {
                    out += " backward";
                }
                for (const MatchExpression* residual : solution.residual) {
                    out += " residual:" + residual->toString();
                }
            }
            if (solution.hasBlockingSort) {
                out += " +SORT";
            }
        }
        return out;
    }

    struct Run {
        std::string ids;        // _id of each result, in order.
        std::string stages;     // Winning plan, e.g. "FETCH > IXSCAN".
        std::size_t rejected;
    };

    Run run(const char* filter, const char* sort = "{}", const char* hint = "{}") {
        FindCommandRequest request;
        request.nss = kNss;
        request.filter = fromjson(filter);
        request.sort = fromjson(sort);
        request.hint = fromjson(hint);
        auto query = CanonicalQuery::canonicalize(std::move(request)).getValue();
        auto executor = getExecutorFind(op(), collection(), std::move(query));
        Run result;
        BSONObj doc;
        while (executor->getNext(&doc) == PlanExecutor::ADVANCED) {
            result.ids += (result.ids.empty() ? "" : " ") + doc["_id"].toString(false);
        }
        const BSONObj planner = executor->explainQueryPlanner();
        for (BSONObj stage = planner["winningPlan"].embeddedObject(); !stage.isEmpty();
             stage = stage["inputStage"].isABSONObj() ? stage["inputStage"].embeddedObject() : BSONObj()) {
            result.stages += (result.stages.empty() ? "" : " > ") + stage["stage"].str();
        }
        result.rejected = static_cast<std::size_t>(planner["rejectedPlans"].embeddedObject().nFields());
        return result;
    }
};

void testNoIndexMeansCollectionScan() {
    Fixture f;
    f.insert("[{_id: 1, a: 1}]");
    CHECK_EQ(f.plans("{a: 1}"), std::string("COLLSCAN"));
    CHECK_EQ(f.plans("{a: 1}", "{a: 1}"), std::string("COLLSCAN +SORT"));
    CHECK_EQ(f.run("{a: 1}").stages, std::string("COLLSCAN"));
}

void testSingleIndexBounds() {
    Fixture f;
    f.insert("[{_id: 1, a: 1}, {_id: 2, a: 5}, {_id: 3, a: 'x'}, {_id: 4}]");
    f.index("{a: 1}");
    CHECK_EQ(f.plans("{a: 5}"), std::string("IXSCAN { a: 1 } a:[[5, 5]]"));
    CHECK_EQ(f.plans("{a: {$gt: 2, $lte: 6}}"), std::string("IXSCAN { a: 1 } a:[(2, 6]]"));
    CHECK_EQ(f.plans("{a: {$in: [5, 1]}, b: 2}"),
             std::string("IXSCAN { a: 1 } a:[[1, 1] [5, 5]] residual:{ b: { $eq: 2 } }"));
    CHECK_EQ(f.plans("{a: null}"), std::string("IXSCAN { a: 1 } a:[[null, null]] residual:{ a: { $eq: null } }"));
    // Not usable on the first field: a collection scan.
    CHECK_EQ(f.plans("{a: {$exists: true}}"), std::string("COLLSCAN"));

    CHECK_EQ(f.run("{a: {$gt: 0}}").ids, std::string("1 2"));
    CHECK_EQ(f.run("{a: {$gt: 0}}").stages, std::string("FETCH > IXSCAN"));
    CHECK_EQ(f.run("{a: {$in: [5, 'x']}}").ids, std::string("2 3"));
    CHECK_EQ(f.run("{a: null}").ids, std::string("4"));
}

void testDescendingIndex() {
    Fixture f;
    f.insert("[{_id: 1, a: 1}, {_id: 2, a: 2}, {_id: 3, a: 3}]");
    f.index("{a: -1}");
    CHECK_EQ(f.plans("{a: {$gte: 2}}"), std::string("IXSCAN { a: -1 } a:[[inf, 2]]"));
    // Index order is descending.
    CHECK_EQ(f.run("{a: {$gte: 2}}").ids, std::string("3 2"));
    CHECK_EQ(f.run("{a: {$in: [1, 3]}}").ids, std::string("3 1"));
}

void testCompoundIndex() {
    Fixture f;
    f.insert("[{_id: 1, a: 1, b: 9}, {_id: 2, a: 1, b: 3}, {_id: 3, a: 2, b: 1}, {_id: 4, a: 1, b: 6}]");
    f.index("{a: 1, b: 1}");
    CHECK_EQ(f.plans("{a: 1, b: {$gt: 5}}"), std::string("IXSCAN { a: 1, b: 1 } a:[[1, 1]] b:[(5, inf]]"));
    CHECK_EQ(f.plans("{b: 3}"), std::string("COLLSCAN"));
    CHECK_EQ(f.plans("{a: {$gte: 1}, b: 3}"), std::string("IXSCAN { a: 1, b: 1 } a:[[1, inf]] b:[[3, 3]]"));
    CHECK_EQ(f.run("{a: 1, b: {$gt: 5}}").ids, std::string("4 1"));
    CHECK_EQ(f.run("{a: {$gte: 1}, b: 3}").ids, std::string("2"));
    // With a fixed, the index is ordered by b: no SORT stage.
    CHECK_EQ(f.plans("{a: 1}", "{b: -1}"), std::string("IXSCAN { a: 1, b: 1 } a:[[1, 1]] b:[[MinKey, MaxKey]] backward"));
    CHECK_EQ(f.run("{a: 1}", "{b: -1}").ids, std::string("1 4 2"));
    CHECK_EQ(f.plans("{a: {$in: [1, 2]}}", "{b: 1}"),
             std::string("IXSCAN { a: 1, b: 1 } a:[[1, 1] [2, 2]] b:[[MinKey, MaxKey]] +SORT"));
    CHECK_EQ(f.run("{a: {$in: [1, 2]}}", "{b: 1}").ids, std::string("3 2 4 1"));
}

void testSortOnlyPlan() {
    Fixture f;
    f.insert("[{_id: 1, a: 2}, {_id: 2, a: 1}, {_id: 3}]");
    f.index("{a: 1}");
    CHECK_EQ(f.plans("{}", "{a: -1}"), std::string("IXSCAN { a: 1 } a:[[MinKey, MaxKey]] backward"));
    const auto run = f.run("{}", "{a: -1}");
    CHECK_EQ(run.ids, std::string("1 2 3"));
    CHECK_EQ(run.stages, std::string("FETCH > IXSCAN"));
}

void testMultikeyBounds() {
    Fixture f;
    f.insert("[{_id: 1, a: [1, 9]}, {_id: 2, a: 4}, {_id: 3, a: [4, 5, 4]}]");
    f.index("{a: 1}");
    // [1, 9] matches {$gt: 2, $lt: 6} (9 > 2 and 1 < 6), so the bounds cannot be intersected.
    CHECK_EQ(f.plans("{a: {$gt: 2, $lt: 6}}"), std::string("IXSCAN { a: 1 } a:[(2, inf]] residual:{ a: { $lt: 6 } }"));
    CHECK_EQ(f.run("{a: {$gt: 2, $lt: 6}}").ids, std::string("2 3 1"));
    // Each document once, although document 3 has the key 4 twice and 5 once.
    CHECK_EQ(f.run("{a: {$gte: 4}}").ids, std::string("2 3 1"));
    // A multikey index does not give a sort order.
    CHECK_EQ(f.plans("{}", "{a: 1}"), std::string("COLLSCAN +SORT"));
}

void testMultikeyCompound() {
    Fixture f;
    f.insert("[{_id: 1, x: [{a: 1, b: 2}, {a: 3, b: 4}]}]");
    f.index("{'x.a': 1, 'x.b': 1}");
    // Both fields go through the array x: only the first may be bounded.
    CHECK_EQ(f.plans("{'x.a': 1, 'x.b': 4}"),
             std::string("IXSCAN { x.a: 1, x.b: 1 } x.a:[[1, 1]] x.b:[[MinKey, MaxKey]] residual:{ x.b: { $eq: 4 } }"));
    CHECK_EQ(f.run("{'x.a': 1, 'x.b': 4}").ids, std::string("1"));
}

void testSparseIndex() {
    Fixture f;
    f.insert("[{_id: 1, a: 1}, {_id: 2}]");
    f.index("{a: 1}", "{sparse: true}");
    CHECK_EQ(f.plans("{a: 1}"), std::string("IXSCAN { a: 1 } a:[[1, 1]]"));
    // Document 2 is not in the index, so neither {a: null} nor a full-index sort may use it.
    CHECK_EQ(f.plans("{a: null}"), std::string("COLLSCAN"));
    CHECK_EQ(f.plans("{}", "{a: 1}"), std::string("COLLSCAN +SORT"));
    CHECK_EQ(f.run("{a: null}").ids, std::string("2"));
}

void testMultiPlanPicksSelectiveIndex() {
    Fixture f;
    std::string docs = "[";
    for (int i = 0; i < 300; ++i) {
        docs += (i ? "," : "") + std::string("{_id: ") + std::to_string(i) + ", a: 1, b: " + std::to_string(i) + "}";
    }
    f.insert((docs + "]").c_str());
    f.index("{a: 1}");
    f.index("{b: 1}");
    CHECK_EQ(f.plans("{a: 1, b: 7}"),
             std::string("IXSCAN { a: 1 } a:[[1, 1]] residual:{ b: { $eq: 7 } } | "
                         "IXSCAN { b: 1 } b:[[7, 7]] residual:{ a: { $eq: 1 } }"));
    const auto run = f.run("{a: 1, b: 7}");
    CHECK_EQ(run.ids, std::string("7"));
    CHECK_EQ(run.stages, std::string("FETCH > IXSCAN"));
    CHECK_EQ(run.rejected, 1u);

    FindCommandRequest request;
    request.nss = kNss;
    request.filter = fromjson("{a: 1, b: 7}");
    auto executor = getExecutorFind(f.op(), f.collection(), CanonicalQuery::canonicalize(std::move(request)).getValue());
    BSONObj doc;
    while (executor->getNext(&doc) == PlanExecutor::ADVANCED) {
    }
    CHECK_EQ(executor->explainQueryPlanner()["winningPlan"]["inputStage"]["indexName"].str(), std::string("b_1"));
    CHECK_EQ(executor->explain()["inputStage"]["keysExamined"].numberLong(), 2LL);

    // A sort the {b: 1} index provides beats a SORT over the less selective {a: 1} scan.
    const auto sorted = f.run("{a: 1, b: {$lt: 3}}", "{b: -1}");
    CHECK_EQ(sorted.ids, std::string("2 1 0"));
    CHECK_EQ(sorted.stages, std::string("FETCH > IXSCAN"));
}

void testHints() {
    Fixture f;
    f.insert("[{_id: 1, a: 1, b: 1}, {_id: 2, a: 2, b: 2}]");
    f.index("{a: 1}");
    f.index("{b: 1}");
    CHECK_EQ(f.plans("{a: 1}", "{}", "{$natural: 1}"), std::string("COLLSCAN"));
    CHECK_EQ(f.plans("{a: 1}", "{}", "{b: 1}"),
             std::string("IXSCAN { b: 1 } b:[[MinKey, MaxKey]] residual:{ a: { $eq: 1 } }"));
    CHECK_EQ(f.plans("{a: 1}", "{}", "{$hint: 'a_1'}"), std::string("IXSCAN { a: 1 } a:[[1, 1]]"));
    CHECK_EQ(f.plans("{a: 1}", "{}", "{c: 1}"),
             std::string("BadValue: error processing query: planner returned error :: caused by :: hint provided "
                         "does not correspond to an existing index"));
    CHECK_EQ(f.run("{a: {$gte: 1}}", "{}", "{b: 1}").ids, std::string("1 2"));
    CHECK_EQ(f.run("{_id: 1}", "{}", "{a: 1}").stages, std::string("FETCH > IXSCAN"));
}

// Whatever plan is chosen, the results must equal those of a collection scan.
void testPlansAgreeWithCollectionScan() {
    Fixture f;
    f.insert("[{_id: 1, a: 1, b: 'x'}, {_id: 2, a: [1, 2, 3], b: 'y'}, {_id: 3, a: null}, {_id: 4},"
             " {_id: 5, a: 2.5, b: ['x', 'z']}, {_id: 6, a: 'str'}, {_id: 7, a: {c: 1}}, {_id: 8, a: [], b: 'x'},"
             " {_id: 9, a: NumberLong(3), b: 'z'}, {_id: 10, a: [[1, 2]], b: 'y'}]");
    f.index("{a: 1}");
    f.index("{b: -1, a: 1}");
    const char* filters[] = {
        "{a: 1}", "{a: {$gt: 1}}", "{a: {$gte: 1, $lt: 3}}", "{a: {$in: [1, 'str', 3]}}", "{a: null}",
        "{a: {c: 1}}", "{b: 'x'}", "{b: 'x', a: 1}", "{b: {$gt: 'x'}, a: {$lt: 3}}", "{a: {$lt: 'zzz'}}",
        "{a: [1, 2]}", "{a: {$exists: false}}", "{b: {$in: ['x', 'y']}, a: {$gte: 2}}", "{}",
    };
    for (const char* filter : filters) {
        const std::string planned = f.run(filter, "{_id: 1}").ids;
        const std::string scanned = f.run(filter, "{_id: 1}", "{$natural: 1}").ids;
        if (planned != scanned) {
            std::cerr << "mismatch for " << filter << ": planned [" << planned << "] scanned [" << scanned << "]\n";
            ++testing::failures;
        }
    }
}

void testCursorSurvivesUntilIndexDropped() {
    Fixture f;
    f.insert("[{_id: 1, a: 1}, {_id: 2, a: 2}, {_id: 3, a: 3}]");
    f.index("{a: 1}");
    FindCommandRequest request;
    request.nss = kNss;
    request.filter = fromjson("{a: {$gt: 0}}");
    request.batchSize = 1;
    const CursorResponse first = runFind(f.op(), request).getValue();
    CHECK_EQ(first.batch.size(), 1u);
    // Writes between batches are fine...
    f.insert("[{_id: 4, a: 4}]");
    const CursorResponse second = runGetMore(f.op(), kNss, first.cursorId, 1).getValue();
    CHECK_EQ(second.batch.front()["_id"].numberInt(), 2);
    // ...but dropping the index kills the query.
    CHECK(dropIndexes(f.op(), kNss, fromjson("{i: 'a_1'}").firstElement()).isOK());
    CHECK_EQ(runGetMore(f.op(), kNss, first.cursorId, 1).getStatus().code(), ErrorCodes::QueryPlanKilled);
}

void testUpdateThroughIndex() {
    Fixture f;
    f.insert("[{_id: 1, a: 1}, {_id: 2, a: 2}, {_id: 3, a: 3}]");
    f.index("{a: 1}");
    // Each document moves forward in the index, ahead of the scan; it must still be updated once.
    const UpdateResult result =
        performUpdate(f.op(), UpdateRequest{kNss, fromjson("{a: {$gt: 0}}"), fromjson("{$inc: {a: 10}}"), true, false})
            .getValue();
    CHECK_EQ(result.numMatched, 3LL);
    CHECK_EQ(f.run("{}", "{_id: 1}").ids, std::string("1 2 3"));
    CHECK_EQ(f.run("{a: {$gt: 10}}").ids, std::string("1 2 3"));
    CHECK_EQ(performDelete(f.op(), DeleteRequest{kNss, fromjson("{a: {$lt: 13}}"), true}).getValue(), 2LL);
    CHECK_EQ(f.run("{}").ids, std::string("3"));
}

} // namespace

int main() {
    testNoIndexMeansCollectionScan();
    testSingleIndexBounds();
    testDescendingIndex();
    testCompoundIndex();
    testSortOnlyPlan();
    testMultikeyBounds();
    testMultikeyCompound();
    testSparseIndex();
    testMultiPlanPicksSelectiveIndex();
    testHints();
    testPlansAgreeWithCollectionScan();
    testCursorSurvivesUntilIndexDropped();
    testUpdateThroughIndex();
    return testing::report("query_planner");
}
