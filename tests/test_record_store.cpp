#include <string>
#include <vector>

#include "check.hpp"
#include "mongo/bson/json.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"
#include "mongo/db/storage/write_unit_of_work.h"

using namespace mongo;

namespace {

// A fresh engine with one table per test.
struct Fixture {
    EphemeralKVEngine engine;
    OperationContext opCtx{engine.newRecoveryUnit()};
    RecordStore* rs = nullptr;

    Fixture() {
        WriteUnitOfWork wuow(&opCtx);
        CHECK(engine.createRecordStore(&opCtx, "collection-0").isOK());
        wuow.commit();
        rs = engine.getRecordStore("collection-0");
    }

    RecordId insert(const std::string& value) {
        WriteUnitOfWork wuow(&opCtx);
        const RecordId id = uassertStatusOK(rs->insertRecord(&opCtx, value.data(), static_cast<int>(value.size())));
        wuow.commit();
        return id;
    }

    std::string read(const RecordId& id) {
        RecordData data;
        if (!rs->findRecord(&opCtx, id, &data)) {
            return "<missing>";
        }
        return std::string(data.data(), data.size());
    }

    std::string scan(bool forward = true) {
        std::string out;
        auto cursor = rs->getCursor(&opCtx, forward);
        while (auto record = cursor->next()) {
            out += std::string(record->data.data(), record->data.size()) + ";";
        }
        return out;
    }
};

void testRecordId() {
    CHECK(RecordId().isNull());
    CHECK(!RecordId().isValid());
    CHECK(RecordId(5).isValid());
    CHECK(RecordId(1) < RecordId(2));
    CHECK(RecordId::minLong() < RecordId(-1));
    CHECK(RecordId(1) < RecordId::maxLong());
    CHECK_EQ(RecordId(42).toString(), std::string("RecordId(42)"));
}

void testRecordDataToBson() {
    const BSONObj doc = fromjson("{a: 1}");
    const RecordData view(doc.objdata(), doc.objsize());
    CHECK(!view.isOwned());
    CHECK(view.toBson().binaryEqual(doc));
    const RecordData owned = view.getOwned();
    CHECK(owned.isOwned());
    CHECK(owned.data() != doc.objdata());
    CHECK(owned.toBson().isOwned());
    CHECK(owned.toBson().binaryEqual(doc));
}

void testInsertAndFind() {
    Fixture f;
    const RecordId a = f.insert("alpha");
    const RecordId b = f.insert("beta");
    CHECK(a.isValid());
    CHECK(a < b);
    CHECK_EQ(f.read(a), std::string("alpha"));
    CHECK_EQ(f.read(b), std::string("beta"));
    CHECK_EQ(f.read(RecordId(999)), std::string("<missing>"));
    CHECK_EQ(f.rs->numRecords(&f.opCtx), 2LL);
    CHECK_EQ(f.rs->dataSize(&f.opCtx), 9LL);
    CHECK_EQ(std::string(f.rs->name()), std::string("ephemeral"));
    CHECK_EQ(f.rs->ident(), std::string("collection-0"));
}

void testInsertRollbackDoesNotReuseIds() {
    Fixture f;
    RecordId rolledBack;
    {
        WriteUnitOfWork wuow(&f.opCtx);
        rolledBack = uassertStatusOK(f.rs->insertRecord(&f.opCtx, "x", 1));
        CHECK_EQ(f.rs->numRecords(&f.opCtx), 1LL);
    }
    CHECK_EQ(f.rs->numRecords(&f.opCtx), 0LL);
    CHECK_EQ(f.rs->dataSize(&f.opCtx), 0LL);
    CHECK_EQ(f.read(rolledBack), std::string("<missing>"));
    CHECK(f.insert("y") > rolledBack);
}

void testUpdate() {
    Fixture f;
    const RecordId id = f.insert("old");
    const RecordData before = f.rs->dataFor(&f.opCtx, id);
    {
        WriteUnitOfWork wuow(&f.opCtx);
        CHECK(f.rs->updateRecord(&f.opCtx, id, "newer", 5).isOK());
        wuow.commit();
    }
    CHECK_EQ(f.read(id), std::string("newer"));
    CHECK_EQ(f.rs->dataSize(&f.opCtx), 5LL);
    // Data obtained before the update still shows the old version.
    CHECK_EQ(std::string(before.data(), before.size()), std::string("old"));

    WriteUnitOfWork wuow(&f.opCtx);
    CHECK_EQ(f.rs->updateRecord(&f.opCtx, RecordId(999), "x", 1).code(), ErrorCodes::NoSuchKey);
}

void testUpdateRollbackRestoresInReverseOrder() {
    Fixture f;
    const RecordId id = f.insert("A");
    {
        WriteUnitOfWork wuow(&f.opCtx);
        CHECK(f.rs->updateRecord(&f.opCtx, id, "BB", 2).isOK());
        CHECK(f.rs->updateRecord(&f.opCtx, id, "CCC", 3).isOK());
        CHECK_EQ(f.read(id), std::string("CCC"));
    }
    // Undoing B->C then A->B ends at A; undoing in insertion order would end at B.
    CHECK_EQ(f.read(id), std::string("A"));
    CHECK_EQ(f.rs->dataSize(&f.opCtx), 1LL);
}

void testDelete() {
    Fixture f;
    const RecordId a = f.insert("a");
    const RecordId b = f.insert("b");
    {
        WriteUnitOfWork wuow(&f.opCtx);
        f.rs->deleteRecord(&f.opCtx, a);
        CHECK_EQ(f.read(a), std::string("<missing>"));
    }
    CHECK_EQ(f.read(a), std::string("a"));
    {
        WriteUnitOfWork wuow(&f.opCtx);
        f.rs->deleteRecord(&f.opCtx, a);
        wuow.commit();
    }
    CHECK_EQ(f.read(a), std::string("<missing>"));
    CHECK_EQ(f.read(b), std::string("b"));
    CHECK_EQ(f.rs->numRecords(&f.opCtx), 1LL);
}

void testInsertThenDeleteInOneUnitRollsBack() {
    Fixture f;
    {
        WriteUnitOfWork wuow(&f.opCtx);
        const RecordId id = uassertStatusOK(f.rs->insertRecord(&f.opCtx, "tmp", 3));
        f.rs->deleteRecord(&f.opCtx, id);
    }
    CHECK_EQ(f.rs->numRecords(&f.opCtx), 0LL);
    CHECK_EQ(f.rs->dataSize(&f.opCtx), 0LL);
}

void testCursorOrder() {
    Fixture f;
    f.insert("1");
    f.insert("2");
    f.insert("3");
    CHECK_EQ(f.scan(true), std::string("1;2;3;"));
    CHECK_EQ(f.scan(false), std::string("3;2;1;"));

    auto cursor = f.rs->getCursor(&f.opCtx);
    CHECK(cursor->next());
    CHECK(cursor->next());
    CHECK(cursor->next());
    CHECK(!cursor->next());
    // Exhausted cursors stay exhausted even if new records appear.
    f.insert("4");
    CHECK(!cursor->next());
}

void testCursorSurvivesConcurrentChanges() {
    Fixture f;
    const RecordId a = f.insert("a");
    const RecordId b = f.insert("b");
    f.insert("c");

    auto cursor = f.rs->getCursor(&f.opCtx);
    CHECK_EQ(cursor->next()->id, a);
    cursor->save();
    {
        // Delete the record under the cursor and the next one; append a new one.
        WriteUnitOfWork wuow(&f.opCtx);
        f.rs->deleteRecord(&f.opCtx, a);
        f.rs->deleteRecord(&f.opCtx, b);
        CHECK(f.rs->insertRecord(&f.opCtx, "d", 1).isOK());
        wuow.commit();
    }
    CHECK(cursor->restore());
    std::string rest;
    while (auto record = cursor->next()) {
        rest += std::string(record->data.data(), record->data.size());
    }
    CHECK_EQ(rest, std::string("cd"));
}

void testSeekExact() {
    Fixture f;
    f.insert("a");
    const RecordId b = f.insert("b");
    f.insert("c");

    auto cursor = f.rs->getCursor(&f.opCtx);
    const auto found = cursor->seekExact(b);
    CHECK(found.has_value());
    CHECK_EQ(std::string(found->data.data(), found->data.size()), std::string("b"));
    CHECK_EQ(std::string(cursor->next()->data.data(), 1), std::string("c"));
    CHECK(!cursor->seekExact(RecordId(999)).has_value());
}

void testTruncate() {
    Fixture f;
    f.insert("a");
    f.insert("b");
    {
        WriteUnitOfWork wuow(&f.opCtx);
        CHECK(f.rs->truncate(&f.opCtx).isOK());
        CHECK(f.rs->insertRecord(&f.opCtx, "c", 1).isOK());
        CHECK_EQ(f.scan(), std::string("c;"));
    }
    CHECK_EQ(f.scan(), std::string("a;b;"));
    CHECK_EQ(f.rs->dataSize(&f.opCtx), 2LL);
    {
        WriteUnitOfWork wuow(&f.opCtx);
        CHECK(f.rs->truncate(&f.opCtx).isOK());
        wuow.commit();
    }
    CHECK_EQ(f.rs->numRecords(&f.opCtx), 0LL);
}

void testEngineCreateAndDrop() {
    EphemeralKVEngine engine;
    OperationContext opCtx(engine.newRecoveryUnit());

    {
        WriteUnitOfWork wuow(&opCtx);
        CHECK(engine.createRecordStore(&opCtx, "t1").isOK());
        CHECK_EQ(engine.createRecordStore(&opCtx, "t1").code(), ErrorCodes::NamespaceExists);
        // Writes into a table created in the same unit of work roll back before the table goes.
        CHECK(engine.getRecordStore("t1")->insertRecord(&opCtx, "x", 1).isOK());
    }
    CHECK(engine.getRecordStore("t1") == nullptr);

    {
        WriteUnitOfWork wuow(&opCtx);
        CHECK(engine.createRecordStore(&opCtx, "t1").isOK());
        CHECK(engine.createRecordStore(&opCtx, "t2").isOK());
        wuow.commit();
    }
    CHECK(engine.getAllIdents() == std::vector<std::string>({"t1", "t2"}));

    {
        WriteUnitOfWork wuow(&opCtx);
        CHECK(engine.dropIdent(&opCtx, "t1").isOK());
        // The drop is deferred until commit, so the table is still there.
        CHECK(engine.getRecordStore("t1") != nullptr);
    }
    CHECK(engine.getRecordStore("t1") != nullptr);

    {
        WriteUnitOfWork wuow(&opCtx);
        CHECK(engine.dropIdent(&opCtx, "t1").isOK());
        CHECK_EQ(engine.dropIdent(&opCtx, "missing").code(), ErrorCodes::NoSuchKey);
        wuow.commit();
    }
    CHECK(engine.getAllIdents() == std::vector<std::string>({"t2"}));
}

} // namespace

int main() {
    testRecordId();
    testRecordDataToBson();
    testInsertAndFind();
    testInsertRollbackDoesNotReuseIds();
    testUpdate();
    testUpdateRollbackRestoresInReverseOrder();
    testDelete();
    testInsertThenDeleteInOneUnitRollsBack();
    testCursorOrder();
    testCursorSurvivesConcurrentChanges();
    testSeekExact();
    testTruncate();
    testEngineCreateAndDrop();
    return testing::report("record_store");
}
