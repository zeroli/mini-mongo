#include <string>

#include "check.hpp"
#include "mongo/bson/json.h"
#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/dbhelpers.h"
#include "mongo/db/ops/write_ops.h"
#include "mongo/db/service_context.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"

using namespace mongo;

namespace {

const NamespaceString kNss("test.c");

struct Fixture {
    ServiceContext service{std::make_unique<EphemeralKVEngine>()};
    std::unique_ptr<OperationContext> opCtx = service.makeOperationContext();

    explicit Fixture(const char* docs) {
        for (BSONElement doc : fromjson(docs)) {
            uassertStatusOK(Helpers::insert(opCtx.get(), kNss, doc.embeddedObject()));
        }
    }

    StatusWith<UpdateResult> update(const char* query, const char* updateSpec, bool multi = false, bool upsert = false) {
        return performUpdate(opCtx.get(), UpdateRequest{kNss, fromjson(query), fromjson(updateSpec), multi, upsert});
    }

    StatusWith<long long> remove(const char* query, bool multi) {
        return performDelete(opCtx.get(), DeleteRequest{kNss, fromjson(query), multi});
    }

    std::string all() {
        std::string out;
        for (const BSONObj& doc : Helpers::findAll(opCtx.get(), kNss)) {
            out += (out.empty() ? "" : " ") + doc.toString();
        }
        return out;
    }
};

void testUpdateOneAndMany() {
    Fixture f("[{_id: 1, a: 1}, {_id: 2, a: 1}, {_id: 3, a: 2}]");
    UpdateResult one = f.update("{a: 1}", "{$inc: {n: 1}}").getValue();
    CHECK_EQ(one.numMatched, 1LL);
    CHECK_EQ(one.numModified, 1LL);
    CHECK(!one.upsertedId);

    UpdateResult many = f.update("{a: 1}", "{$inc: {n: 1}}", true).getValue();
    CHECK_EQ(many.numMatched, 2LL);
    CHECK_EQ(many.numModified, 2LL);
    CHECK_EQ(f.all(), std::string("{ _id: 1, a: 1, n: 2 } { _id: 2, a: 1, n: 1 } { _id: 3, a: 2 }"));

    // Matching but changing nothing is not a modification.
    UpdateResult noop = f.update("{_id: 3}", "{$set: {a: 2}}").getValue();
    CHECK_EQ(noop.numMatched, 1LL);
    CHECK_EQ(noop.numModified, 0LL);

    UpdateResult none = f.update("{a: 99}", "{$set: {b: 1}}", true).getValue();
    CHECK_EQ(none.numMatched, 0LL);
}

void testPositionalUpdate() {
    Fixture f("[{_id: 1, grades: [85, 80, 80]}, {_id: 2, items: [{sku: 'a', qty: 1}, {sku: 'b', qty: 2}]}]");
    CHECK(f.update("{_id: 1, grades: 80}", "{$set: {'grades.$': 82}}").isOK());
    CHECK(f.update("{'items.sku': 'b'}", "{$inc: {'items.$.qty': 10}}").isOK());
    CHECK_EQ(f.all(), std::string("{ _id: 1, grades: [ 85, 82, 80 ] } "
                                  "{ _id: 2, items: [ { sku: \"a\", qty: 1 }, { sku: \"b\", qty: 12 } ] }"));
    CHECK_EQ(f.update("{_id: 1}", "{$set: {'grades.$': 0}}").getStatus().code(), ErrorCodes::BadValue);
}

void testReplace() {
    Fixture f("[{_id: 1, a: 1, b: 1}]");
    CHECK_EQ(f.update("{_id: 1}", "{c: 3}").getValue().numModified, 1LL);
    CHECK_EQ(f.all(), std::string("{ _id: 1, c: 3 }"));
    CHECK_EQ(f.update("{_id: 1}", "{_id: 2, c: 3}").getStatus().code(), ErrorCodes::ImmutableField);
    CHECK_EQ(f.update("{_id: 1}", "{$set: {_id: 2}}").getStatus().code(), ErrorCodes::ImmutableField);
    CHECK_EQ(f.update("{}", "{c: 4}", true).getStatus().code(), ErrorCodes::FailedToParse);
    // Setting _id to its current value is fine.
    CHECK(f.update("{_id: 1}", "{$set: {_id: 1}}").isOK());
}

void testUpsert() {
    Fixture f("[]");
    UpdateResult inserted = f.update("{sku: 'x', 'dims.h': 2}", "{$inc: {qty: 5}, $setOnInsert: {created: true}}", false, true).getValue();
    CHECK_EQ(inserted.numMatched, 0LL);
    CHECK(inserted.upsertedId.has_value());
    CHECK_EQ(inserted.upsertedId->firstElement().type(), jstOID);
    const std::string all = f.all();
    // Query equalities seed the document (as a sorted $set), then the update applies.
    CHECK(all.find("dims: { h: 2 }, sku: \"x\", created: true, qty: 5 }") != std::string::npos);

    // Second time it matches, so $setOnInsert does not apply.
    UpdateResult updated = f.update("{sku: 'x'}", "{$inc: {qty: 5}, $setOnInsert: {created: false}}", false, true).getValue();
    CHECK_EQ(updated.numMatched, 1LL);
    CHECK(!updated.upsertedId);
    CHECK(f.all().find("created: true, qty: 10") != std::string::npos);

    UpdateResult withId = f.update("{_id: 'k'}", "{v: 1}", false, true).getValue();
    CHECK_EQ(withId.upsertedId->toString(), std::string("{ _id: \"k\" }"));
    CHECK(f.all().find("{ _id: \"k\", v: 1 }") != std::string::npos);

    // An upsert into a missing collection creates it.
    auto opCtx = f.service.makeOperationContext();
    CHECK(performUpdate(opCtx.get(), UpdateRequest{NamespaceString("test.fresh"), fromjson("{a: 1}"),
                                                   fromjson("{$set: {b: 1}}"), false, true}).isOK());
    CHECK(CollectionCatalog::get(opCtx.get())->lookupCollectionByNamespace(NamespaceString("test.fresh")) != nullptr);
}

void testMultiUpdateIsNotAtomic() {
    Fixture f("[{_id: 1, a: 1}, {_id: 2, a: 'x'}, {_id: 3, a: 3}]");
    const Status status = f.update("{}", "{$inc: {a: 1}}", true).getStatus();
    CHECK_EQ(status.code(), ErrorCodes::TypeMismatch);
    // Each document is its own unit of work: the first update stays, the third never ran.
    CHECK_EQ(f.all(), std::string("{ _id: 1, a: 2 } { _id: 2, a: \"x\" } { _id: 3, a: 3 }"));
}

void testUpdateErrors() {
    Fixture f("[{_id: 1}]");
    CHECK_EQ(f.update("{$bad: 1}", "{$set: {a: 1}}").getStatus().code(), ErrorCodes::BadValue);
    CHECK_EQ(f.update("{}", "{$bogus: {a: 1}}").getStatus().code(), ErrorCodes::FailedToParse);
    UpdateResult missing = performUpdate(f.opCtx.get(), UpdateRequest{NamespaceString("test.none"), BSONObj(),
                                                                       fromjson("{$set: {a: 1}}"), true, false})
                               .getValue();
    CHECK_EQ(missing.numMatched, 0LL);
}

void testDelete() {
    Fixture f("[{_id: 1, a: 1}, {_id: 2, a: 1}, {_id: 3, a: 2}, {_id: 4, a: 1}]");
    CHECK_EQ(f.remove("{a: 1}", false).getValue(), 1LL);
    CHECK_EQ(f.all(), std::string("{ _id: 2, a: 1 } { _id: 3, a: 2 } { _id: 4, a: 1 }"));
    CHECK_EQ(f.remove("{a: 1}", true).getValue(), 2LL);
    CHECK_EQ(f.all(), std::string("{ _id: 3, a: 2 }"));
    CHECK_EQ(f.remove("{a: 9}", true).getValue(), 0LL);
    CHECK_EQ(f.remove("{$bad: 1}", true).getStatus().code(), ErrorCodes::BadValue);
    CHECK_EQ(performDelete(f.opCtx.get(), DeleteRequest{NamespaceString("test.none"), BSONObj(), true}).getValue(), 0LL);
}

} // namespace

int main() {
    testUpdateOneAndMany();
    testPositionalUpdate();
    testReplace();
    testUpsert();
    testMultiUpdateIsNotAtomic();
    testUpdateErrors();
    testDelete();
    return testing::report("write_ops");
}
