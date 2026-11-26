#include <string>
#include <vector>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/bson/json.h"
#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/catalog/create_collection.h"
#include "mongo/db/dbhelpers.h"
#include "mongo/db/ops/insert.h"
#include "mongo/db/service_context.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"
#include "mongo/db/storage/write_unit_of_work.h"

using namespace mongo;

namespace {

struct Fixture {
    ServiceContext service{std::make_unique<EphemeralKVEngine>()};
    std::unique_ptr<OperationContext> opCtx = service.makeOperationContext();

    OperationContext* op() {
        return opCtx.get();
    }

    CollectionCatalog* catalog() {
        return CollectionCatalog::get(op());
    }
};

std::vector<std::string> names(const std::vector<NamespaceString>& namespaces) {
    std::vector<std::string> out;
    for (const auto& nss : namespaces) {
        out.push_back(nss.ns());
    }
    return out;
}

void testFixDocumentForInsert() {
    const BSONObj withIdFirst = fromjson("{_id: 1, a: 2}");
    const BSONObj unchanged = fixDocumentForInsert(withIdFirst).getValue();
    CHECK_EQ(unchanged.objdata(), withIdFirst.objdata());

    const BSONObj moved = fixDocumentForInsert(fromjson("{a: 2, _id: 1, b: 3}")).getValue();
    CHECK_EQ(moved.toString(), std::string("{ _id: 1, a: 2, b: 3 }"));

    const BSONObj generated = fixDocumentForInsert(fromjson("{a: 2}")).getValue();
    CHECK_EQ(generated.firstElement().type(), jstOID);
    CHECK_EQ(generated.nFields(), 2);

    CHECK_EQ(fixDocumentForInsert(fromjson("{_id: [1]}")).getStatus().code(), ErrorCodes::InvalidIdField);
    CHECK_EQ(fixDocumentForInsert(fromjson("{_id: /x/}")).getStatus().code(), ErrorCodes::InvalidIdField);
    CHECK_EQ(fixDocumentForInsert(fromjson("{_id: undefined}")).getStatus().code(), ErrorCodes::InvalidIdField);
    CHECK_EQ(fixDocumentForInsert(fromjson("{_id: {a: {$b: 1}}}")).getStatus().code(),
             ErrorCodes::DollarPrefixedFieldName);
    CHECK(fixDocumentForInsert(fromjson("{_id: {a: 1}}")).isOK());
    CHECK_EQ(fixDocumentForInsert(fromjson("{_id: 1, _id: 2}")).getStatus().code(), ErrorCodes::BadValue);

    const std::string big(kBSONObjMaxUserSize, 'x');
    CHECK_EQ(fixDocumentForInsert(BSON("s" << big)).getStatus().code(), ErrorCodes::BadValue);
}

void testUserAllowedCreateNS() {
    CHECK(userAllowedCreateNS(NamespaceString("test.users")).isOK());
    CHECK_EQ(userAllowedCreateNS(NamespaceString("test")).code(), ErrorCodes::InvalidNamespace);
    CHECK_EQ(userAllowedCreateNS(NamespaceString("te st.users")).code(), ErrorCodes::InvalidNamespace);
    CHECK_EQ(userAllowedCreateNS(NamespaceString("test.a$b")).code(), ErrorCodes::InvalidNamespace);
    CHECK_EQ(userAllowedCreateNS(NamespaceString("test.system.foo")).code(), ErrorCodes::InvalidNamespace);
    CHECK_EQ(userAllowedCreateNS(NamespaceString("test", std::string(251, 'c'))).code(),
             ErrorCodes::InvalidNamespace);
}

void testCreateAndDrop() {
    Fixture f;
    const NamespaceString users("test.users");
    CHECK(createCollection(f.op(), users).isOK());
    CHECK_EQ(createCollection(f.op(), users).code(), ErrorCodes::NamespaceExists);
    CHECK_EQ(createCollection(f.op(), NamespaceString("test.$bad")).code(), ErrorCodes::InvalidNamespace);
    CHECK(createCollection(f.op(), NamespaceString("test.orders")).isOK());
    CHECK(createCollection(f.op(), NamespaceString("shop.items")).isOK());

    const Collection* collection = f.catalog()->lookupCollectionByNamespace(users);
    CHECK(collection != nullptr);
    CHECK_EQ(collection->ns(), users);
    CHECK(f.service.getStorageEngine()->getRecordStore(collection->getRecordStore()->ident()) != nullptr);

    CHECK(f.catalog()->getAllDbNames() == std::vector<std::string>({"shop", "test"}));
    CHECK(names(f.catalog()->getAllCollectionNamesFromDb("test")) ==
          std::vector<std::string>({"test.orders", "test.users"}));

    const std::string ident = collection->getRecordStore()->ident();
    CHECK(dropCollection(f.op(), users).isOK());
    CHECK(f.catalog()->lookupCollectionByNamespace(users) == nullptr);
    CHECK(f.service.getStorageEngine()->getRecordStore(ident) == nullptr);
    CHECK_EQ(dropCollection(f.op(), users).code(), ErrorCodes::NamespaceNotFound);

    CHECK(dropDatabase(f.op(), "test").isOK());
    CHECK(f.catalog()->getAllDbNames() == std::vector<std::string>({"shop"}));
}

void testCatalogChangesRollBack() {
    Fixture f;
    const NamespaceString nss("test.c");
    {
        WriteUnitOfWork wuow(f.op());
        CHECK(createCollection(f.op(), nss).isOK());
        CHECK(f.catalog()->lookupCollectionByNamespace(nss) != nullptr);
    }
    CHECK(f.catalog()->lookupCollectionByNamespace(nss) == nullptr);
    CHECK(f.service.getStorageEngine()->getAllIdents() == std::vector<std::string>{DurableCatalog::kIdent});

    CHECK(createCollection(f.op(), nss).isOK());
    CHECK(Helpers::insert(f.op(), nss, fromjson("{_id: 1}")).isOK());
    {
        WriteUnitOfWork wuow(f.op());
        CHECK(dropCollection(f.op(), nss).isOK());
        CHECK(f.catalog()->lookupCollectionByNamespace(nss) == nullptr);
    }
    // The drop rolled back: the collection and its data are back.
    CHECK_EQ(Helpers::count(f.op(), nss), 1LL);
}

void testCollectionDocuments() {
    Fixture f;
    const NamespaceString nss("test.c");
    CHECK(createCollection(f.op(), nss).isOK());
    Collection* collection = f.catalog()->lookupCollectionByNamespace(nss);

    RecordId id;
    {
        WriteUnitOfWork wuow(f.op());
        id = collection->insertDocument(f.op(), fromjson("{_id: 1, v: 'a'}")).getValue();
        // 1.0 equals 1 as an _id.
        const auto duplicate = collection->insertDocument(f.op(), fromjson("{_id: 1.0, v: 'b'}"));
        CHECK_EQ(duplicate.getStatus().code(), ErrorCodes::DuplicateKey);
        CHECK_EQ(duplicate.getStatus().reason(),
                 std::string("E11000 duplicate key error collection: test.c index: _id_ dup key: { _id: 1.0 }"));
        wuow.commit();
    }
    CHECK_EQ(collection->docFor(f.op(), id).toString(), std::string("{ _id: 1, v: \"a\" }"));
    CHECK_EQ(collection->numRecords(f.op()), 1LL);

    {
        WriteUnitOfWork wuow(f.op());
        CHECK(collection->updateDocument(f.op(), id, fromjson("{_id: 1, v: 'z'}")).isOK());
        CHECK_EQ(collection->updateDocument(f.op(), id, fromjson("{_id: 2, v: 'z'}")).code(),
                 ErrorCodes::ImmutableField);
        CHECK_EQ(collection->updateDocument(f.op(), id, fromjson("{_id: 1.0, v: 'z'}")).code(),
                 ErrorCodes::ImmutableField);
        wuow.commit();
    }
    CHECK_EQ(collection->docFor(f.op(), id)["v"].String(), std::string("z"));

    const BSONObj key = fromjson("{_id: NumberLong(1)}");
    CHECK(collection->findRecordIdById(f.op(), key.firstElement()) == id);
    {
        WriteUnitOfWork wuow(f.op());
        collection->deleteDocument(f.op(), id);
        wuow.commit();
    }
    CHECK(!collection->findRecordIdById(f.op(), key.firstElement()));
}

void testHelpers() {
    Fixture f;
    const NamespaceString nss("test.people");

    // Inserting into a missing collection creates it implicitly.
    const BSONObj stored = Helpers::insert(f.op(), nss, fromjson("{name: 'Ann', _id: 7}")).getValue();
    CHECK_EQ(stored.toString(), std::string("{ _id: 7, name: \"Ann\" }"));
    CHECK(f.catalog()->lookupCollectionByNamespace(nss) != nullptr);

    CHECK(Helpers::insert(f.op(), nss, fromjson("{name: 'Bob'}")).isOK());
    CHECK_EQ(Helpers::insert(f.op(), nss, fromjson("{_id: 7}")).getStatus().code(), ErrorCodes::DuplicateKey);
    CHECK_EQ(Helpers::insert(f.op(), NamespaceString("test.a$b"), fromjson("{}")).getStatus().code(),
             ErrorCodes::InvalidNamespace);
    CHECK_EQ(Helpers::count(f.op(), nss), 2LL);

    const auto all = Helpers::findAll(f.op(), nss);
    CHECK_EQ(all.size(), 2u);
    CHECK_EQ(all[0]["name"].String(), std::string("Ann"));
    CHECK_EQ(all[1]["name"].String(), std::string("Bob"));
    CHECK(all[1]["_id"].type() == jstOID);

    const BSONObj idQuery = fromjson("{_id: 7}");
    CHECK_EQ(Helpers::findById(f.op(), nss, idQuery.firstElement())->toString(),
             std::string("{ _id: 7, name: \"Ann\" }"));
    CHECK_EQ(Helpers::deleteById(f.op(), nss, idQuery.firstElement()), 1LL);
    CHECK_EQ(Helpers::deleteById(f.op(), nss, idQuery.firstElement()), 0LL);
    CHECK(!Helpers::findById(f.op(), nss, idQuery.firstElement()));
    CHECK(Helpers::findAll(f.op(), NamespaceString("test.missing")).empty());
    CHECK_EQ(Helpers::count(f.op(), NamespaceString("test.missing")), 0LL);
}

void testFailedInsertDoesNotCreateCollection() {
    Fixture f;
    const NamespaceString nss("test.fresh");
    {
        WriteUnitOfWork outer(f.op());
        CHECK(Helpers::insert(f.op(), nss, fromjson("{_id: 1}")).isOK());
        // Abort the enclosing unit of work: both the insert and the implicit create roll back.
    }
    CHECK(f.catalog()->lookupCollectionByNamespace(nss) == nullptr);
}

} // namespace

int main() {
    testFixDocumentForInsert();
    testUserAllowedCreateNS();
    testCreateAndDrop();
    testCatalogChangesRollBack();
    testCollectionDocuments();
    testHelpers();
    testFailedInsertDoesNotCreateCollection();
    return testing::report("catalog");
}
