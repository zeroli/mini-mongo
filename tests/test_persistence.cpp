#include <filesystem>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/dbdirectclient.h"
#include "mongo/db/service_context.h"
#include "mongo/db/storage/durable/durable_kv_engine.h"
#include "mongo/db/storage/write_unit_of_work.h"

using namespace mongo;

namespace {

namespace fs = std::filesystem;

class TempDir {
public:
    TempDir() : path_(fs::temp_directory_path() / ("minimongo-data-" + std::to_string(std::random_device()()))) {
        fs::create_directories(path_);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }

    std::string path() const {
        return path_.string();
    }

private:
    fs::path path_;
};

// Destroying an engine without a checkpoint is what a crash (or kill -9) of mongod leaves behind:
// a checkpoint from some time ago and the journal written since.
std::unique_ptr<DurableKVEngine> open(const TempDir& dir) {
    return std::make_unique<DurableKVEngine>(dir.path());
}

std::string recordString(RecordStore* recordStore, long long id) {
    RecordData data;
    if (!recordStore->findRecord(nullptr, RecordId(id), &data)) {
        return "<missing>";
    }
    return std::string(data.data(), static_cast<std::size_t>(data.size()));
}

void insert(OperationContext* opCtx, RecordStore* recordStore, const std::string& value) {
    CHECK(recordStore->insertRecord(opCtx, value.data(), static_cast<int>(value.size())).isOK());
}

void testCommittedWritesSurviveCrash() {
    TempDir dir;
    {
        auto engine = open(dir);
        OperationContext opCtx(engine->newRecoveryUnit());
        {
            WriteUnitOfWork wuow(&opCtx);
            CHECK(engine->createRecordStore(&opCtx, "t").isOK());
            insert(&opCtx, engine->getRecordStore("t"), "a");
            insert(&opCtx, engine->getRecordStore("t"), "b");
            wuow.commit();
        }
        RecordStore* table = engine->getRecordStore("t");
        {
            WriteUnitOfWork wuow(&opCtx);
            insert(&opCtx, table, "never committed");
        }
        {
            WriteUnitOfWork wuow(&opCtx);
            CHECK(table->updateRecord(&opCtx, RecordId(1), "A", 1).isOK());
            table->deleteRecord(&opCtx, RecordId(2));
            wuow.commit();
        }
    }
    auto engine = open(dir);
    CHECK(engine->recoveryStats().fromCheckpoint);
    CHECK_EQ(engine->recoveryStats().entriesApplied, 2LL);
    RecordStore* table = engine->getRecordStore("t");
    CHECK(table != nullptr);
    CHECK_EQ(table->numRecords(nullptr), 1LL);
    CHECK_EQ(recordString(table, 1), std::string("A"));
    CHECK_EQ(recordString(table, 2), std::string("<missing>"));

    // Record ids continue after the recovered ones.
    OperationContext opCtx(engine->newRecoveryUnit());
    WriteUnitOfWork wuow(&opCtx);
    CHECK(table->insertRecord(&opCtx, "c", 1).getValue().getLong() > 2);
    wuow.commit();
}

void testCheckpointEmptiesJournal() {
    TempDir dir;
    {
        auto engine = open(dir);
        OperationContext opCtx(engine->newRecoveryUnit());
        WriteUnitOfWork create(&opCtx);
        CHECK(engine->createRecordStore(&opCtx, "t").isOK());
        create.commit();
        for (int i = 0; i < 5; ++i) {
            WriteUnitOfWork wuow(&opCtx);
            insert(&opCtx, engine->getRecordStore("t"), "before " + std::to_string(i));
            wuow.commit();
        }
        engine->checkpoint();
        CHECK_EQ(fs::file_size(DurableKVEngine::journalPath(dir.path())), 0u);
        WriteUnitOfWork wuow(&opCtx);
        insert(&opCtx, engine->getRecordStore("t"), "after");
        wuow.commit();
    }
    auto engine = open(dir);
    CHECK_EQ(engine->recoveryStats().checkpointLsn, 6LL);
    CHECK_EQ(engine->recoveryStats().entriesApplied, 1LL);
    CHECK_EQ(engine->getRecordStore("t")->numRecords(nullptr), 6LL);
    CHECK_EQ(recordString(engine->getRecordStore("t"), 6), std::string("after"));
}

void testJournalAlreadyInCheckpointIsSkipped() {
    TempDir dir;
    const std::string journal = DurableKVEngine::journalPath(dir.path());
    const std::string saved = journal + ".saved";
    {
        auto engine = open(dir);
        OperationContext opCtx(engine->newRecoveryUnit());
        WriteUnitOfWork wuow(&opCtx);
        CHECK(engine->createRecordStore(&opCtx, "t").isOK());
        insert(&opCtx, engine->getRecordStore("t"), "x");
        wuow.commit();
        fs::copy_file(journal, saved);
        engine->checkpoint();
    }
    // As if the crash came after the checkpoint was written but before the journal was emptied.
    fs::copy_file(saved, journal, fs::copy_options::overwrite_existing);
    auto engine = open(dir);
    CHECK_EQ(engine->recoveryStats().entriesSkipped, 1LL);
    CHECK_EQ(engine->recoveryStats().entriesApplied, 0LL);
    CHECK_EQ(engine->getRecordStore("t")->numRecords(nullptr), 1LL);
}

void testTornJournalTail() {
    TempDir dir;
    const std::string journal = DurableKVEngine::journalPath(dir.path());
    {
        auto engine = open(dir);
        OperationContext opCtx(engine->newRecoveryUnit());
        for (const char* value : {"one", "two"}) {
            WriteUnitOfWork wuow(&opCtx);
            if (!engine->getRecordStore("t")) {
                CHECK(engine->createRecordStore(&opCtx, "t").isOK());
            }
            insert(&opCtx, engine->getRecordStore("t"), value);
            wuow.commit();
        }
    }
    fs::resize_file(journal, fs::file_size(journal) - 2);
    auto engine = open(dir);
    CHECK_EQ(engine->recoveryStats().entriesApplied, 1LL);
    CHECK(engine->recoveryStats().tornBytes > 0);
    CHECK_EQ(recordString(engine->getRecordStore("t"), 1), std::string("one"));
    CHECK_EQ(recordString(engine->getRecordStore("t"), 2), std::string("<missing>"));
    // Recovery ended with a checkpoint, so the torn bytes are gone for good.
    CHECK_EQ(fs::file_size(journal), 0u);
}

void testIndexTablesAndDrops() {
    TempDir dir;
    {
        auto engine = open(dir);
        OperationContext opCtx(engine->newRecoveryUnit());
        WriteUnitOfWork wuow(&opCtx);
        CHECK(engine->createSortedDataInterface(&opCtx, "i", Ordering::make(BSON("a" << -1 << "b" << 1)), true).isOK());
        CHECK(engine->createRecordStore(&opCtx, "gone").isOK());
        SortedDataInterface* index = engine->getSortedDataInterface("i");
        index->insert(&opCtx, "k1", BSON("" << 1));
        index->insert(&opCtx, "k2", BSON("" << 2));
        wuow.commit();
        engine->checkpoint();
        WriteUnitOfWork more(&opCtx);
        index->unindex(&opCtx, "k1");
        index->insert(&opCtx, "k3", BSON("" << 3));
        CHECK(engine->dropIdent(&opCtx, "gone").isOK());
        more.commit();
    }
    auto engine = open(dir);
    SortedDataInterface* index = engine->getSortedDataInterface("i");
    CHECK(index != nullptr);
    CHECK(index->isUnique());
    CHECK(index->getOrdering() == Ordering::make(BSON("a" << -1 << "b" << 1)));
    CHECK_EQ(index->numEntries(nullptr), 2LL);
    CHECK(engine->getRecordStore("gone") == nullptr);
    CHECK(engine->getAllIdents() == std::vector<std::string>{"i"});
}

void testMissingDbPath() {
    TempDir dir;
    CHECK_THROWS_CODE(DurableKVEngine((fs::path(dir.path()) / "missing").string()), ErrorCodes::NonExistentPath);
}

BSONObj run(DBDirectClient& client, const BSONObj& command) {
    return client.runCommandChecked("test", command);
}

long long count(DBDirectClient& client, const char* collection, const BSONObj& query) {
    return run(client, BSON("count" << collection << "query" << query))["n"].numberLong();
}

void testServerRestart() {
    TempDir dir;
    {
        ServiceContext service(open(dir));
        DBDirectClient client(&service);
        run(client, BSON("insert" << "users" << "documents"
                                  << BSON_ARRAY(BSON("_id" << 1 << "email" << "a@x" << "tags" << BSON_ARRAY("red" << "blue"))
                                                << BSON("_id" << 2 << "email" << "b@x" << "tags" << BSON_ARRAY("red")))));
        run(client, BSON("createIndexes" << "users" << "indexes"
                                         << BSON_ARRAY(BSON("key" << BSON("email" << 1) << "name" << "email_1" << "unique" << true)
                                                       << BSON("key" << BSON("tags" << 1) << "name" << "tags_1"))));
        run(client, BSON("insert" << "tmp" << "documents" << BSON_ARRAY(BSON("_id" << 1))));
        run(client, BSON("drop" << "tmp"));
        run(client, BSON("update" << "users" << "updates"
                                  << BSON_ARRAY(BSON("q" << BSON("_id" << 2) << "u" << BSON("$push" << BSON("tags" << "green"))))));
        // No clean shutdown: the ServiceContext and engine just go away.
    }
    ServiceContext service(open(dir));
    DBDirectClient client(&service);
    CHECK_EQ(count(client, "users", BSONObj()), 2LL);
    CHECK_EQ(count(client, "users", BSON("tags" << "green")), 1LL);
    CHECK_EQ(count(client, "users", BSON("tags" << "red")), 2LL);
    CHECK_EQ(count(client, "tmp", BSONObj()), 0LL);

    const BSONObj indexes = run(client, BSON("listIndexes" << "users"));
    CHECK_EQ(indexes["cursor"].embeddedObject()["firstBatch"].embeddedObject().nFields(), 3);
    const BSONObj collections = run(client, BSON("listCollections" << 1 << "nameOnly" << true));
    CHECK_EQ(collections["cursor"].embeddedObject()["firstBatch"].embeddedObject().nFields(), 1);

    // The unique index works on the recovered data...
    const BSONObj duplicate = run(client, BSON("insert" << "users" << "documents"
                                                        << BSON_ARRAY(BSON("_id" << 3 << "email" << "a@x"))));
    CHECK_EQ(duplicate["writeErrors"].embeddedObject().firstElement().embeddedObject()["code"].numberInt(),
             static_cast<int>(ErrorCodes::DuplicateKey));
    // ...and the multikey index was recognized as multikey again.
    const BSONObj explain =
        run(client, BSON("explain" << BSON("find" << "users" << "filter" << BSON("tags" << "red")) << "verbosity"
                                   << "queryPlanner"));
    CHECK(explain.toString().find("\"isMultiKey\": true") != std::string::npos ||
          explain.toString().find("isMultiKey: true") != std::string::npos);

    // New tables do not reuse the names of recovered ones.
    run(client, BSON("insert" << "fresh" << "documents" << BSON_ARRAY(BSON("_id" << 1))));
    CHECK_EQ(count(client, "fresh", BSONObj()), 1LL);
    CHECK_EQ(count(client, "users", BSONObj()), 2LL);
}

void testConcurrentWritersRecover() {
    TempDir dir;
    constexpr int kThreads = 4;
    constexpr int kDocs = 100;
    {
        ServiceContext service(open(dir));
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&service, t] {
                DBDirectClient client(&service);
                const std::string collection = "c" + std::to_string(t);
                for (int i = 0; i < kDocs; ++i) {
                    run(client, BSON("insert" << collection << "documents" << BSON_ARRAY(BSON("_id" << i))));
                }
            });
        }
        // A checkpoint in the middle of the writes.
        service.checkpoint();
        for (auto& thread : threads) {
            thread.join();
        }
    }
    ServiceContext service(open(dir));
    DBDirectClient client(&service);
    for (int t = 0; t < kThreads; ++t) {
        CHECK_EQ(count(client, ("c" + std::to_string(t)).c_str(), BSONObj()), static_cast<long long>(kDocs));
    }
}

void testFsyncCommand() {
    TempDir dir;
    {
        ServiceContext service(open(dir));
        DBDirectClient client(&service);
        run(client, BSON("insert" << "c" << "documents" << BSON_ARRAY(BSON("_id" << 1))));
        CHECK_EQ(client.runCommandChecked("admin", BSON("fsync" << 1))["numFiles"].numberInt(), 1);
    }
    auto engine = open(dir);
    CHECK_EQ(engine->recoveryStats().entriesApplied, 0LL);
    ServiceContext service(std::move(engine));
    DBDirectClient client(&service);
    CHECK_EQ(count(client, "c", BSONObj()), 1LL);
}

} // namespace

int main() {
    testCommittedWritesSurviveCrash();
    testCheckpointEmptiesJournal();
    testJournalAlreadyInCheckpointIsSkipped();
    testTornJournalTail();
    testIndexTablesAndDrops();
    testMissingDbPath();
    testServerRestart();
    testConcurrentWritersRecover();
    testFsyncCommand();
    return testing::report("persistence");
}
