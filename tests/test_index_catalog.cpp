#include <string>
#include <vector>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"
#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/catalog/create_collection.h"
#include "mongo/db/catalog/create_indexes.h"
#include "mongo/db/catalog/index_key_validate.h"
#include "mongo/db/dbhelpers.h"
#include "mongo/db/exec/idhack.h"
#include "mongo/db/ops/write_ops.h"
#include "mongo/db/query/canonical_query.h"
#include "mongo/db/query/get_executor.h"
#include "mongo/db/service_context.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"
#include "mongo/db/storage/write_unit_of_work.h"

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

    Collection* collection() {
        return CollectionCatalog::get(op())->lookupCollectionByNamespace(kNss);
    }

    StatusWith<BSONObj> createIndex(const char* spec) {
        return createIndexes(op(), kNss, {fromjson(spec)});
    }

    // "key@recordId" for every entry of the named index, in index order.
    std::string entries(const char* indexName) {
        const IndexCatalogEntry* entry = collection()->getIndexCatalog()->findIndexByName(indexName);
        if (!entry) {
            return "<no index>";
        }
        auto cursor = entry->accessMethod()->getSortedDataInterface()->newCursor(op(), true);
        std::string out;
        while (auto current = cursor->next()) {
            std::string values;
            for (const BSONElement& element : current->key) {
                values += (values.empty() ? "" : ",") + element.toString(false);
            }
            out += (out.empty() ? "" : " ") + values + "@" + std::to_string(current->loc.getLong());
        }
        return out;
    }

    std::string indexNames() {
        std::string out;
        for (const IndexCatalogEntry* entry : collection()->getIndexCatalog()->getEntries()) {
            out += (out.empty() ? "" : " ") + entry->descriptor()->indexName();
        }
        return out;
    }
};

void testIdIndexOnCreate() {
    Fixture f;
    CHECK(createCollection(f.op(), kNss).isOK());
    CHECK_EQ(f.indexNames(), std::string("_id_"));
    const IndexCatalogEntry* idIndex = f.collection()->getIndexCatalog()->findIdIndex();
    CHECK_EQ(idIndex->descriptor()->infoObj().toString(), std::string("{ v: 2, key: { _id: 1 }, name: \"_id_\" }"));
    CHECK(idIndex->descriptor()->unique());
    // One record store and one index table, besides the durable catalog.
    CHECK_EQ(f.service.getStorageEngine()->getAllIdents().size(), 3u);

    f.insert("[{_id: 2}, {_id: 'x'}, {_id: 1}]");
    CHECK_EQ(f.entries("_id_"), std::string("1@3 2@1 \"x\"@2"));
}

void testValidateSpec() {
    using index_key_validate::validateIndexSpec;
    CHECK_EQ(validateIndexSpec(fromjson("{name: 'a_1', key: {a: 1}, sparse: false, unique: 1}")).getValue().toString(),
             std::string("{ v: 2, key: { a: 1 }, name: \"a_1\", unique: true }"));
    CHECK_EQ(validateIndexSpec(fromjson("{name: 'x', key: {}}")).getStatus().code(), ErrorCodes::CannotCreateIndex);
    CHECK_EQ(validateIndexSpec(fromjson("{name: 'x', key: {a: 0}}")).getStatus().reason(),
             std::string("Values in the index key pattern cannot be 0."));
    CHECK_EQ(validateIndexSpec(fromjson("{name: 'x', key: {a: 'hashed'}}")).getStatus().code(),
             ErrorCodes::NotImplemented);
    CHECK_EQ(validateIndexSpec(fromjson("{name: 'x', key: {a: 'nope'}}")).getStatus().reason(),
             std::string("Unknown index plugin 'nope'"));
    CHECK_EQ(validateIndexSpec(fromjson("{name: 'x', key: {a: {b: 1}}}")).getStatus().reason(),
             std::string("Values in v:2 index key pattern cannot be of type object. Only numbers > 0, numbers < 0, "
                         "and strings are allowed."));
    CHECK_EQ(validateIndexSpec(fromjson("{name: 'x', key: {'a..b': 1}}")).getStatus().code(),
             ErrorCodes::CannotCreateIndex);
    CHECK_EQ(validateIndexSpec(fromjson("{name: 'x', key: {$a: 1}}")).getStatus().code(),
             ErrorCodes::CannotCreateIndex);
    CHECK_EQ(validateIndexSpec(fromjson("{name: 'x', key: {a: 1}, foo: 1}")).getStatus().code(),
             ErrorCodes::InvalidIndexSpecificationOption);
    CHECK_EQ(validateIndexSpec(fromjson("{key: {a: 1}}")).getStatus().code(), ErrorCodes::FailedToParse);
    CHECK_EQ(validateIndexSpec(fromjson("{name: 'x', key: {a: 1}, v: 1}")).getStatus().code(),
             ErrorCodes::CannotCreateIndex);
}

void testMakeIndexName() {
    CHECK_EQ(IndexDescriptor::makeIndexName(fromjson("{a: 1, 'b.c': -1}")), std::string("a_1_b.c_-1"));
    CHECK_EQ(IndexDescriptor::makeIndexName(fromjson("{a: 1.0, b: 1.5}")), std::string("a_1_b_1.5"));
}

void testBuildOnExistingData() {
    Fixture f;
    f.insert("[{_id: 1, a: 3}, {_id: 2, a: [1, 2]}, {_id: 3}, {_id: 4, a: 'x'}]");
    const BSONObj reply = f.createIndex("{key: {a: 1}, name: 'a_1'}").getValue();
    CHECK_EQ(reply.toString(),
             std::string("{ createdCollectionAutomatically: false, numIndexesBefore: 1, numIndexesAfter: 2, ok: 1 }"));
    CHECK_EQ(f.entries("a_1"), std::string("null@3 1@2 2@2 3@1 \"x\"@4"));
    const IndexCatalogEntry* index = f.collection()->getIndexCatalog()->findIndexByName("a_1");
    CHECK(index->isMultikey());

    // Same spec again: nothing to do.
    CHECK_EQ(f.createIndex("{key: {a: 1}, name: 'a_1'}").getValue().toString(),
             std::string("{ numIndexesBefore: 2, numIndexesAfter: 2, note: \"all indexes already exist\", ok: 1 }"));
}

void testCreateIndexCreatesCollection() {
    Fixture f;
    CHECK_EQ(f.createIndex("{key: {a: 1}, name: 'a_1'}").getValue().toString(),
             std::string("{ createdCollectionAutomatically: true, numIndexesBefore: 1, numIndexesAfter: 2, ok: 1 }"));
    CHECK_EQ(f.indexNames(), std::string("_id_ a_1"));
}

void testSpecConflicts() {
    Fixture f;
    CHECK(f.createIndex("{key: {a: 1}, name: 'a_1'}").isOK());
    CHECK_EQ(f.createIndex("{key: {b: 1}, name: 'a_1'}").getStatus().code(), ErrorCodes::IndexKeySpecsConflict);
    CHECK_EQ(f.createIndex("{key: {a: 1}, name: 'a_1', unique: true}").getStatus().code(),
             ErrorCodes::IndexOptionsConflict);
    CHECK_EQ(f.createIndex("{key: {a: 1}, name: 'other'}").getStatus().reason(),
             std::string("Index already exists with a different name: a_1"));
    CHECK_EQ(f.createIndex("{key: {a: 1}, name: 'other', sparse: true}").getStatus().code(),
             ErrorCodes::IndexOptionsConflict);
    // A different direction is a different index.
    CHECK(f.createIndex("{key: {a: -1}, name: 'a_-1'}").isOK());
    CHECK_EQ(f.indexNames(), std::string("_id_ a_1 a_-1"));
}

void testUniqueIndexBuildFailsCleanly() {
    Fixture f;
    f.insert("[{_id: 1, a: 1}, {_id: 2, a: [2, 1]}]");
    const std::size_t identsBefore = f.service.getStorageEngine()->getAllIdents().size();
    const Status status = f.createIndex("{key: {a: 1}, name: 'a_1', unique: true}").getStatus();
    CHECK_EQ(status.code(), ErrorCodes::DuplicateKey);
    CHECK_EQ(status.reason(), std::string("E11000 duplicate key error collection: test.c index: a_1 dup key: { a: 1 }"));
    CHECK_EQ(f.indexNames(), std::string("_id_"));
    CHECK_EQ(f.service.getStorageEngine()->getAllIdents().size(), identsBefore);
}

void testUniqueInsert() {
    Fixture f;
    CHECK(f.createIndex("{key: {a: 1, b: 1}, name: 'a_1_b_1', unique: true}").isOK());
    f.insert("[{_id: 1, a: 1, b: 1}, {_id: 2, a: 1, b: 2}, {_id: 3, a: 1}]");
    const Status duplicate = Helpers::insert(f.op(), kNss, fromjson("{_id: 4, a: 1.0, b: NumberLong(2)}")).getStatus();
    CHECK_EQ(duplicate.reason(),
             std::string("E11000 duplicate key error collection: test.c index: a_1_b_1 dup key: { a: 1.0, b: 2 }"));
    // A missing field is null, so a second document without b collides with _id 3.
    CHECK_EQ(Helpers::insert(f.op(), kNss, fromjson("{_id: 5, a: 1, b: null}")).getStatus().code(),
             ErrorCodes::DuplicateKey);
    CHECK_EQ(Helpers::count(f.op(), kNss), 3LL);

    // Even if the caller ignores the error and commits, nothing of the failed insert remains.
    {
        WriteUnitOfWork wuow(f.op());
        CHECK(!f.collection()->insertDocument(f.op(), fromjson("{_id: 6, a: 1, b: 1}")).isOK());
        wuow.commit();
    }
    CHECK_EQ(Helpers::count(f.op(), kNss), 3LL);
    CHECK_EQ(f.entries("_id_"), std::string("1@1 2@2 3@3"));
}

void testSparseUnique() {
    Fixture f;
    CHECK(f.createIndex("{key: {a: 1}, name: 'a_1', unique: true, sparse: true}").isOK());
    f.insert("[{_id: 1}, {_id: 2}, {_id: 3, a: 1}]");
    CHECK_EQ(f.entries("a_1"), std::string("1@3"));
    CHECK_EQ(Helpers::insert(f.op(), kNss, fromjson("{_id: 4, a: 1}")).getStatus().code(), ErrorCodes::DuplicateKey);
}

void testParallelArraysRejected() {
    Fixture f;
    CHECK(f.createIndex("{key: {a: 1, b: 1}, name: 'a_1_b_1'}").isOK());
    const Status status = Helpers::insert(f.op(), kNss, fromjson("{_id: 1, a: [1], b: [2]}")).getStatus();
    CHECK_EQ(status.code(), ErrorCodes::CannotIndexParallelArrays);
    CHECK_EQ(status.reason(), std::string("cannot index parallel arrays [b] [a]"));
    CHECK_EQ(Helpers::count(f.op(), kNss), 0LL);
    CHECK_EQ(f.entries("_id_"), std::string(""));
}

void testUpdateAndDeleteMaintainIndexes() {
    Fixture f;
    CHECK(f.createIndex("{key: {a: 1}, name: 'a_1', unique: true}").isOK());
    f.insert("[{_id: 1, a: 1, n: 0}, {_id: 2, a: 2, n: 0}]");

    CHECK(performUpdate(f.op(), UpdateRequest{kNss, fromjson("{_id: 1}"), fromjson("{$set: {a: [5, 6]}}"), false, false})
              .isOK());
    CHECK_EQ(f.entries("a_1"), std::string("2@2 5@1 6@1"));

    // Changing an unindexed field leaves the index alone.
    CHECK(performUpdate(f.op(), UpdateRequest{kNss, fromjson("{}"), fromjson("{$inc: {n: 1}}"), true, false}).isOK());
    CHECK_EQ(f.entries("a_1"), std::string("2@2 5@1 6@1"));

    // A duplicate fails the whole update of that document: document and indexes are unchanged.
    const auto duplicate =
        performUpdate(f.op(), UpdateRequest{kNss, fromjson("{_id: 2}"), fromjson("{$set: {a: 6}}"), false, false});
    CHECK_EQ(duplicate.getStatus().code(), ErrorCodes::DuplicateKey);
    CHECK_EQ(Helpers::findById(f.op(), kNss, fromjson("{_id: 2}").firstElement())->toString(),
             std::string("{ _id: 2, a: 2, n: 1 }"));
    CHECK_EQ(f.entries("a_1"), std::string("2@2 5@1 6@1"));

    // Swapping in a value the same document already had is not a conflict with itself.
    CHECK(performUpdate(f.op(), UpdateRequest{kNss, fromjson("{_id: 1}"), fromjson("{$set: {a: [6, 7]}}"), false, false})
              .isOK());
    CHECK_EQ(f.entries("a_1"), std::string("2@2 6@1 7@1"));

    CHECK_EQ(performDelete(f.op(), DeleteRequest{kNss, fromjson("{a: 7}"), false}).getValue(), 1LL);
    CHECK_EQ(f.entries("a_1"), std::string("2@2"));
    CHECK_EQ(f.entries("_id_"), std::string("2@2"));
}

void testDropIndexes() {
    Fixture f;
    CHECK(f.createIndex("{key: {a: 1}, name: 'a_1'}").isOK());
    CHECK(f.createIndex("{key: {b: -1}, name: 'b_-1'}").isOK());
    CHECK(f.createIndex("{key: {c: 1}, name: 'c_1'}").isOK());
    const BSONObj args = fromjson("{name: 'a_1', key: {b: -1}, missing: 'zz', all: '*', id: '_id_', bad: 5}");

    CHECK_EQ(dropIndexes(f.op(), kNss, args["name"]).getValue().toString(), std::string("{ nIndexesWas: 4, ok: 1 }"));
    CHECK_EQ(dropIndexes(f.op(), kNss, args["key"]).getValue().toString(), std::string("{ nIndexesWas: 3, ok: 1 }"));
    CHECK_EQ(dropIndexes(f.op(), kNss, args["missing"]).getStatus().reason(),
             std::string("index not found with name [zz]"));
    CHECK_EQ(dropIndexes(f.op(), kNss, args["key"]).getStatus().reason(),
             std::string("can't find index with key: { b: -1 }"));
    CHECK_EQ(dropIndexes(f.op(), kNss, args["id"]).getStatus().code(), ErrorCodes::InvalidOptions);
    CHECK_EQ(dropIndexes(f.op(), kNss, args["bad"]).getStatus().code(), ErrorCodes::TypeMismatch);
    CHECK_EQ(dropIndexes(f.op(), kNss, args["all"]).getValue().toString(),
             std::string("{ nIndexesWas: 2, msg: \"non-_id indexes dropped for collection\", ok: 1 }"));
    CHECK_EQ(f.indexNames(), std::string("_id_"));
    CHECK_EQ(dropIndexes(f.op(), NamespaceString("test.none"), args["all"]).getStatus().code(),
             ErrorCodes::NamespaceNotFound);

    // Index tables are dropped with their collection.
    CHECK(dropCollection(f.op(), kNss).isOK());
    CHECK(f.service.getStorageEngine()->getAllIdents() == std::vector<std::string>{DurableCatalog::kIdent});
}

void testIndexChangesRollBack() {
    Fixture f;
    f.insert("[{_id: 1, a: 1}]");
    {
        WriteUnitOfWork wuow(f.op());
        CHECK(f.createIndex("{key: {a: 1}, name: 'a_1'}").isOK());
        CHECK_EQ(f.indexNames(), std::string("_id_ a_1"));
    }
    CHECK_EQ(f.indexNames(), std::string("_id_"));
    CHECK_EQ(f.service.getStorageEngine()->getAllIdents().size(), 3u);

    CHECK(f.createIndex("{key: {a: 1}, name: 'a_1'}").isOK());
    {
        WriteUnitOfWork wuow(f.op());
        CHECK(dropIndexes(f.op(), kNss, fromjson("{i: 'a_1'}").firstElement()).isOK());
    }
    CHECK_EQ(f.indexNames(), std::string("_id_ a_1"));
    CHECK_EQ(f.entries("a_1"), std::string("1@1"));
}

std::string explainStage(Fixture& f, const char* filter) {
    FindCommandRequest request;
    request.nss = kNss;
    request.filter = fromjson(filter);
    auto executor = getExecutorFind(f.op(), f.collection(), CanonicalQuery::canonicalize(std::move(request)).getValue());
    BSONObj doc;
    long long returned = 0;
    while (executor->getNext(&doc) == PlanExecutor::ADVANCED) {
        ++returned;
    }
    const BSONObj stats = executor->explain();
    return std::string(stats["stage"].valueStringData()) + " returned " + std::to_string(returned);
}

void testIdHack() {
    Fixture f;
    f.insert("[{_id: 1, a: 1}, {_id: 2, a: 2}, {_id: {x: 1}}]");
    CHECK_EQ(explainStage(f, "{_id: 2}"), std::string("IDHACK returned 1"));
    CHECK_EQ(explainStage(f, "{_id: 2.0}"), std::string("IDHACK returned 1"));
    CHECK_EQ(explainStage(f, "{_id: 9}"), std::string("IDHACK returned 0"));
    CHECK_EQ(explainStage(f, "{_id: {x: 1}}"), std::string("IDHACK returned 1"));
    // Other _id predicates go through the query planner, which uses the _id index too.
    CHECK_EQ(explainStage(f, "{_id: {$gt: 1}}"), std::string("FETCH returned 1"));
    CHECK_EQ(explainStage(f, "{_id: 1, a: 1}"), std::string("FETCH returned 1"));
    CHECK(!IDHackStage::supportsQuery(fromjson("{_id: [1]}")));
    CHECK(!IDHackStage::supportsQuery(fromjson("{_id: /x/}")));
}

} // namespace

int main() {
    testIdIndexOnCreate();
    testValidateSpec();
    testMakeIndexName();
    testBuildOnExistingData();
    testCreateIndexCreatesCollection();
    testSpecConflicts();
    testUniqueIndexBuildFailsCleanly();
    testUniqueInsert();
    testSparseUnique();
    testParallelArraysRejected();
    testUpdateAndDeleteMaintainIndexes();
    testDropIndexes();
    testIndexChangesRollBack();
    testIdHack();
    return testing::report("index_catalog");
}
