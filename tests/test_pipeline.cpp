#include <string>

#include "check.hpp"
#include "mongo/bson/json.h"
#include "mongo/db/catalog/create_indexes.h"
#include "mongo/db/dbhelpers.h"
#include "mongo/db/pipeline/pipeline.h"
#include "mongo/db/service_context.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"

using namespace mongo;

namespace {

const NamespaceString kNss("test.orders");

struct Fixture {
    ServiceContext service{std::make_unique<EphemeralKVEngine>()};
    std::unique_ptr<OperationContext> opCtx = service.makeOperationContext();

    Fixture() {
        const char* docs =
            "[{_id: 1, item: 'apple', qty: 5, price: 2, tags: ['fruit', 'red']},"
            " {_id: 2, item: 'pear', qty: 10, price: 3, tags: ['fruit']},"
            " {_id: 3, item: 'kale', qty: 2, price: 4, tags: []},"
            " {_id: 4, item: 'apple', qty: 1, price: 2},"
            " {_id: 5, item: 'plum', qty: 7, price: 1.5, tags: null}]";
        for (BSONElement doc : fromjson(docs)) {
            uassertStatusOK(Helpers::insert(opCtx.get(), kNss, doc.embeddedObject()));
        }
    }

    // The results joined by " | ", or "Code: message".
    std::string run(const char* pipeline) {
        const BSONObj wrapper = fromjson(std::string("{p: ") + pipeline + "}");
        auto results = runAggregate(opCtx.get(), kNss, wrapper.firstElement());
        if (!results.isOK()) {
            return std::to_string(results.getStatus().code()) + ": " + results.getStatus().reason();
        }
        std::string out;
        for (const BSONObj& doc : results.getValue()) {
            out += (out.empty() ? "" : " | ") + doc.toString();
        }
        return out;
    }

    BSONObj explain(const char* pipeline) {
        const BSONObj wrapper = fromjson(std::string("{p: ") + pipeline + "}");
        return explainAggregate(opCtx.get(), kNss, wrapper.firstElement()).getValue();
    }

    // Stage names after optimization and cursor attachment, e.g. "$cursor $group".
    std::string stageNames(const char* pipeline) {
        std::string out;
        // Range-for only extends the lifetime of the final temporary, so keep the reply.
        const BSONObj explained = explain(pipeline);
        for (const BSONElement& stage : explained["stages"].embeddedObject()) {
            out += (out.empty() ? "" : " ") + std::string(stage.embeddedObject().firstElement().fieldNameStringData());
        }
        return out;
    }
};

void testMatchProjectSortLimit() {
    Fixture f;
    CHECK_EQ(f.run("[{$match: {qty: {$gte: 5}}}, {$project: {_id: 0, item: 1}}]"),
             std::string("{ item: \"apple\" } | { item: \"pear\" } | { item: \"plum\" }"));
    CHECK_EQ(f.run("[{$sort: {qty: -1}}, {$skip: 1}, {$limit: 2}, {$project: {qty: 1}}]"),
             std::string("{ _id: 5, qty: 7 } | { _id: 1, qty: 5 }"));
    CHECK_EQ(f.run("[{$addFields: {total: {$multiply: ['$qty', '$price']}}}, {$match: {total: {$gt: 9}}},"
                   " {$project: {total: 1}}]"),
             std::string("{ _id: 1, total: 10 } | { _id: 2, total: 30 } | { _id: 5, total: 10.5 }"));
    CHECK_EQ(f.run("[]").size() > 0, true);
}

void testGroup() {
    Fixture f;
    CHECK_EQ(f.run("[{$group: {_id: '$item', n: {$sum: 1}, qty: {$sum: '$qty'}, avg: {$avg: '$price'}}},"
                   " {$sort: {_id: 1}}]"),
             std::string("{ _id: \"apple\", n: 2, qty: 6, avg: 2.0 } | { _id: \"kale\", n: 1, qty: 2, avg: 4.0 } | "
                         "{ _id: \"pear\", n: 1, qty: 10, avg: 3.0 } | { _id: \"plum\", n: 1, qty: 7, avg: 1.5 }"));
    CHECK_EQ(f.run("[{$group: {_id: null, max: {$max: '$qty'}, min: {$min: '$price'}, first: {$first: '$item'},"
                   " last: {$last: '$item'}, items: {$addToSet: '$item'}, count: {$count: {}}}}]"),
             std::string("{ _id: null, max: 10, min: 1.5, first: \"apple\", last: \"plum\", "
                         "items: [ \"apple\", \"pear\", \"kale\", \"plum\" ], count: 5 }"));
    // A compound key; 2 and 2.0 would be the same group.
    CHECK_EQ(f.run("[{$match: {item: 'apple'}}, {$group: {_id: {item: '$item', price: '$price'}, ids: {$push: '$_id'}}}]"),
             std::string("{ _id: { item: \"apple\", price: 2 }, ids: [ 1, 4 ] }"));
    CHECK_EQ(f.run("[{$group: {n: {$sum: 1}}}]"), std::string("15955: a group specification must include an _id"));
    CHECK_EQ(f.run("[{$group: {_id: 1, n: {$median: 1}}}]"), std::string("15952: unknown group operator '$median'"));
    CHECK_EQ(f.run("[{$group: {_id: 1, n: 1}}]"), std::string("40234: The field 'n' must be an accumulator object"));
    // No input, no groups.
    CHECK_EQ(f.run("[{$match: {qty: 100}}, {$group: {_id: null, n: {$sum: 1}}}]"), std::string(""));
}

void testUnwindAndCount() {
    Fixture f;
    CHECK_EQ(f.run("[{$unwind: '$tags'}, {$project: {tags: 1}}]"),
             std::string("{ _id: 1, tags: \"fruit\" } | { _id: 1, tags: \"red\" } | { _id: 2, tags: \"fruit\" }"));
    CHECK_EQ(f.run("[{$unwind: {path: '$tags', includeArrayIndex: 'i', preserveNullAndEmptyArrays: true}},"
                   " {$project: {tags: 1, i: 1}}]"),
             std::string("{ _id: 1, tags: \"fruit\", i: 0 } | { _id: 1, tags: \"red\", i: 1 } | "
                         "{ _id: 2, tags: \"fruit\", i: 0 } | { _id: 3, i: null } | { _id: 4, i: null } | "
                         "{ _id: 5, tags: null, i: null }"));
    CHECK_EQ(f.run("[{$unwind: '$tags'}, {$group: {_id: '$tags', n: {$sum: 1}}}, {$sort: {n: -1}}]"),
             std::string("{ _id: \"fruit\", n: 2 } | { _id: \"red\", n: 1 }"));
    CHECK_EQ(f.run("[{$unwind: 'tags'}]"),
             std::string("28818: path option to $unwind stage should be prefixed with a '$': tags"));
    CHECK_EQ(f.run("[{$match: {price: 2}}, {$count: 'apples'}]"), std::string("{ apples: 2 }"));
    CHECK_EQ(f.run("[{$count: 'a.b'}]"), std::string("40160: the count field cannot contain '.'"));
}

void testReplaceRootAndUnset() {
    Fixture f;
    CHECK_EQ(f.run("[{$match: {_id: 1}}, {$replaceRoot: {newRoot: {name: '$item', q: '$qty'}}}]"),
             std::string("{ name: \"apple\", q: 5 }"));
    CHECK_EQ(f.run("[{$match: {_id: 2}}, {$replaceWith: {x: 1}}]"), std::string("{ x: 1 }"));
    CHECK_EQ(f.run("[{$match: {_id: 2}}, {$unset: ['tags', 'price']}, {$set: {cheap: false}}]"),
             std::string("{ _id: 2, item: \"pear\", qty: 10, cheap: false }"));
    CHECK_EQ(f.run("[{$replaceRoot: {newRoot: '$tags'}}]").substr(0, 6), std::string("40228:"));
}

void testStageErrors() {
    Fixture f;
    CHECK_EQ(f.run("[{$bogus: 1}]"), std::string("40324: Unrecognized pipeline stage name: '$bogus'"));
    CHECK_EQ(f.run("[{$match: {}, $limit: 1}]"),
             std::string("40323: A pipeline stage specification object must contain exactly one field."));
    CHECK_EQ(f.run("[{$limit: 0}]"), std::string("15958: the limit must be positive"));
    CHECK_EQ(f.run("[{$sort: {}}]"), std::string("15976: $sort stage must have at least one sort key"));
    CHECK_EQ(f.run("{}"), std::string("14: 'pipeline' option must be specified as an array"));
    CHECK_EQ(f.run("[{$project: {x: {$add: ['$item', 1]}}}]"),
             std::string("16554: $add only supports numeric or date types, not string"));
}

void testOptimizationAndPushdown() {
    Fixture f;
    // $match and $sort move into the find; the rest stays in the pipeline.
    CHECK_EQ(f.stageNames("[{$match: {qty: {$gt: 1}}}, {$sort: {qty: 1}}, {$group: {_id: '$item'}}]"),
             std::string("$cursor $group"));
    // $sort then $match: the match moves in front and both are pushed down.
    CHECK_EQ(f.stageNames("[{$sort: {qty: 1}}, {$match: {qty: {$gt: 1}}}, {$project: {qty: 1}}]"),
             std::string("$cursor $project"));
    // Two $match stages merge.
    CHECK_EQ(f.stageNames("[{$project: {qty: 1}}, {$match: {qty: 1}}, {$match: {_id: 4}}]"),
             std::string("$cursor $project $match"));
    // $skip/$limit after a later $sort fold into a top-k sort.
    const BSONObj sorted = f.explain("[{$project: {qty: 1}}, {$sort: {qty: -1}}, {$skip: 1}, {$limit: 2}]");
    CHECK_EQ(sorted["stages"].embeddedObject()["2"].embeddedObject().toString(),
             std::string("{ $sort: { sortKey: { qty: -1 }, limit: 3 } }"));
    CHECK_EQ(sorted["stages"].embeddedObject()["3"].embeddedObject().toString(), std::string("{ $skip: 1 }"));
    // A $match after a limited $sort must not move before it.
    CHECK_EQ(f.run("[{$project: {qty: 1}}, {$sort: {qty: -1}}, {$limit: 2}, {$match: {qty: {$lt: 10}}}]"),
             std::string("{ _id: 5, qty: 7 }"));
}

void testPushdownUsesIndex() {
    Fixture f;
    uassertStatusOK(createIndexes(f.opCtx.get(), kNss, {fromjson("{key: {qty: 1}, name: 'qty_1'}")}));
    const BSONObj explain = f.explain("[{$match: {qty: {$gte: 5}}}, {$group: {_id: null, n: {$sum: 1}}}]");
    const BSONObj cursor = explain["stages"].embeddedObject()["0"].embeddedObject()["$cursor"].embeddedObject();
    const BSONObj winning = cursor["queryPlanner"].embeddedObject()["winningPlan"].embeddedObject();
    CHECK_EQ(winning["inputStage"].embeddedObject()["indexName"].str(), std::string("qty_1"));
    CHECK_EQ(f.run("[{$match: {qty: {$gte: 5}}}, {$group: {_id: null, n: {$sum: 1}}}]"),
             std::string("{ _id: null, n: 3 }"));
    // The index also provides the pushed-down sort.
    CHECK_EQ(f.run("[{$sort: {qty: -1}}, {$limit: 2}, {$project: {qty: 1}}]"),
             std::string("{ _id: 2, qty: 10 } | { _id: 5, qty: 7 }"));
}

void testMissingCollection() {
    Fixture f;
    const BSONObj wrapper = fromjson("{p: [{$count: 'n'}]}");
    CHECK(runAggregate(f.opCtx.get(), NamespaceString("test.none"), wrapper.firstElement()).getValue().empty());
}

} // namespace

int main() {
    testMatchProjectSortLimit();
    testGroup();
    testUnwindAndCount();
    testReplaceRootAndUnset();
    testStageErrors();
    testOptimizationAndPushdown();
    testPushdownUsesIndex();
    testMissingCollection();
    return testing::report("pipeline");
}
