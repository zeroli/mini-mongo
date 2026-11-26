#include <atomic>
#include <filesystem>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/db_raii.h"
#include "mongo/db/dbdirectclient.h"
#include "mongo/db/repl/background_sync.h"
#include "mongo/db/repl/oplog.h"
#include "mongo/db/repl/replication_coordinator.h"
#include "mongo/db/service_context.h"
#include "mongo/db/storage/durable/durable_kv_engine.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"
#include "mongo/db/storage/write_unit_of_work.h"

using namespace mongo;
using repl::ReplicationCoordinator;

namespace {

namespace fs = std::filesystem;
using MemberState = ReplicationCoordinator::MemberState;

// One replica set member, talked to in-process.
struct Member {
    ServiceContext service;
    DBDirectClient client{&service};

    Member(std::unique_ptr<KVEngine> engine, MemberState state) : service(std::move(engine)) {
        auto opCtx = service.makeOperationContext();
        service.getReplicationCoordinator()->startReplication(opCtx.get(), "rs0", state,
                                                              state == MemberState::kSecondary ? "primary:1" : "");
    }

    explicit Member(MemberState state) : Member(std::make_unique<EphemeralKVEngine>(), state) {}

    BSONObj run(std::string_view db, const BSONObj& command) {
        return client.runCommandChecked(db, command);
    }

    // Every document of the collection in _id order.
    std::vector<BSONObj> findAll(std::string_view db, const std::string& collection) {
        std::vector<BSONObj> docs;
        BSONObj reply = run(db, BSON("find" << collection << "sort" << BSON("_id" << 1) << "batchSize" << 1'000));
        const char* batchField = "firstBatch";
        while (true) {
            const BSONObj cursor = reply["cursor"].embeddedObject();
            for (const BSONElement& doc : cursor[batchField].embeddedObject()) {
                docs.push_back(doc.embeddedObject().getOwned());
            }
            if (cursor["id"].numberLong() == 0) {
                return docs;
            }
            reply = run(db, BSON("getMore" << cursor["id"].numberLong() << "collection" << collection));
            batchField = "nextBatch";
        }
    }

    std::vector<BSONObj> oplog() {
        return findAll("local", "oplog.rs");
    }

    std::string dump(std::string_view db, const std::string& collection) {
        std::string out;
        for (const BSONObj& doc : findAll(db, collection)) {
            out += doc.toString() + "\n";
        }
        return out;
    }

    std::string indexNames(const std::string& collection) {
        const BSONObj reply = run("test", BSON("listIndexes" << collection));
        std::string out;
        for (const BSONElement& spec : reply["cursor"].embeddedObject()["firstBatch"].embeddedObject()) {
            out += spec.embeddedObject()["name"].str() + " ";
        }
        return out;
    }
};

BSONArray docs(const BSONObj& doc) {
    return BSON_ARRAY(doc);
}

std::string opTypes(const std::vector<BSONObj>& entries) {
    std::string out;
    for (const BSONObj& entry : entries) {
        out += entry["op"].str();
        if (entry["op"].str() == "c") {
            out += ":" + std::string(entry["o"].embeddedObject().firstElement().fieldNameStringData());
        }
        out += " ";
    }
    return out;
}

void testWritesProduceOplogEntries() {
    Member primary(MemberState::kPrimary);
    primary.run("test", BSON("insert" << "c" << "documents" << docs(BSON("_id" << 1 << "a" << 1))));
    primary.run("test", BSON("update" << "c" << "updates"
                                      << BSON_ARRAY(BSON("q" << BSON("_id" << 1) << "u" << BSON("$set" << BSON("a" << 2))))));
    primary.run("test", BSON("delete" << "c" << "deletes" << BSON_ARRAY(BSON("q" << BSON("_id" << 1) << "limit" << 1))));
    primary.run("test", BSON("createIndexes" << "c" << "indexes" << BSON_ARRAY(BSON("key" << BSON("a" << 1) << "name" << "a_1"))));
    primary.run("test", BSON("dropIndexes" << "c" << "index" << "a_1"));
    primary.run("test", BSON("drop" << "c"));
    // Neither the local database nor a failed write is replicated.
    primary.run("local", BSON("insert" << "notes" << "documents" << docs(BSON("_id" << 1))));
    primary.run("test", BSON("insert" << "d" << "documents" << docs(BSON("_id" << 1))));
    primary.run("test", BSON("insert" << "d" << "documents" << docs(BSON("_id" << 1))));

    const std::vector<BSONObj> entries = primary.oplog();
    CHECK_EQ(opTypes(entries), std::string("c:create i u d c:createIndexes c:dropIndexes c:drop c:create i "));
    CHECK_EQ(entries[0]["ns"].str(), std::string("test.$cmd"));
    CHECK_EQ(entries[2]["ns"].str(), std::string("test.c"));
    // An update logs the whole new document, a delete only the _id.
    CHECK_EQ(entries[2]["o"].embeddedObject().toString(), std::string("{ _id: 1, a: 2 }"));
    CHECK_EQ(entries[2]["o2"].embeddedObject().toString(), std::string("{ _id: 1 }"));
    CHECK_EQ(entries[3]["o"].embeddedObject().toString(), std::string("{ _id: 1 }"));
    for (std::size_t i = 1; i < entries.size(); ++i) {
        CHECK(entries[i - 1]["ts"].timestamp() < entries[i]["ts"].timestamp());
        CHECK(entries[i]["_id"].timestamp() == entries[i]["ts"].timestamp());
    }
}

void testStandaloneHasNoOplog() {
    ServiceContext service(std::make_unique<EphemeralKVEngine>());
    DBDirectClient client(&service);
    client.runCommandChecked("test", BSON("insert" << "c" << "documents" << docs(BSON("_id" << 1))));
    const BSONObj collections = client.runCommandChecked("local", BSON("listCollections" << 1));
    CHECK(collections["cursor"].embeddedObject()["firstBatch"].embeddedObject().isEmpty());
    CHECK_THROWS_CODE(client.runCommandChecked("admin", BSON("replSetGetStatus" << 1)), ErrorCodes::NoReplicationEnabled);
    CHECK(client.runCommandChecked("admin", BSON("hello" << 1))["setName"].eoo());
}

void testRolledBackWriteIsNeverVisible() {
    Member primary(MemberState::kPrimary);
    primary.run("test", BSON("insert" << "c" << "documents" << docs(BSON("_id" << 1))));
    const std::size_t before = primary.oplog().size();
    {
        auto writer = primary.service.makeOperationContext();
        AutoGetCollection autoCollection(writer.get(), NamespaceString("test.c"), MODE_IX);
        WriteUnitOfWork wuow(writer.get());
        CHECK(autoCollection.getCollection()->insertDocument(writer.get(), BSON("_id" << 2)).isOK());
        // The entry is in the oplog's table but not visible: the unit of work may still abort.
        CHECK_EQ(primary.oplog().size(), before);
    }
    CHECK_EQ(primary.oplog().size(), before);
    primary.run("test", BSON("insert" << "c" << "documents" << docs(BSON("_id" << 3))));
    CHECK_EQ(primary.oplog().size(), before + 1);
}

void writeVariety(Member& primary) {
    primary.run("test", BSON("insert" << "users" << "documents"
                                      << BSON_ARRAY(BSON("_id" << 1 << "name" << "Alice" << "tags" << BSON_ARRAY("a" << "b"))
                                                    << BSON("_id" << 2 << "name" << "Bob") << BSON("_id" << 3 << "name" << "Carol"))));
    primary.run("test", BSON("createIndexes" << "users" << "indexes"
                                             << BSON_ARRAY(BSON("key" << BSON("name" << 1) << "name" << "name_1" << "unique" << true))));
    primary.run("test", BSON("update" << "users" << "updates"
                                      << BSON_ARRAY(BSON("q" << BSONObj() << "u" << BSON("$inc" << BSON("visits" << 1)) << "multi" << true)
                                                    << BSON("q" << BSON("_id" << 9) << "u" << BSON("$set" << BSON("name" << "Zed"))
                                                                << "upsert" << true))));
    primary.run("test", BSON("delete" << "users" << "deletes" << BSON_ARRAY(BSON("q" << BSON("_id" << 2) << "limit" << 1))));
    primary.run("test", BSON("insert" << "tmp" << "documents" << docs(BSON("_id" << 1))));
    primary.run("test", BSON("drop" << "tmp"));
    primary.run("other", BSON("insert" << "x" << "documents" << docs(BSON("_id" << 1))));
    primary.run("other", BSON("dropDatabase" << 1));
}

void testSecondaryCatchesUp() {
    Member primary(MemberState::kPrimary);
    Member secondary(MemberState::kSecondary);
    writeVariety(primary);

    repl::BackgroundSync sync(&secondary.service, nullptr, std::chrono::milliseconds(10));
    const long long applied = sync.syncOnce(primary.client);
    CHECK_EQ(applied, static_cast<long long>(primary.oplog().size()));
    CHECK_EQ(sync.syncOnce(primary.client), 0LL);

    CHECK_EQ(secondary.dump("test", "users"), primary.dump("test", "users"));
    CHECK_EQ(secondary.indexNames("users"), std::string("_id_ name_1 "));
    CHECK(secondary.findAll("test", "tmp").empty());
    CHECK(secondary.findAll("other", "x").empty());
    // The secondary keeps the same entries in its own oplog.
    CHECK_EQ(opTypes(secondary.oplog()), opTypes(primary.oplog()));
    CHECK(secondary.oplog().back()["ts"].timestamp() == primary.oplog().back()["ts"].timestamp());

    // More writes arrive with the next round.
    primary.run("test", BSON("insert" << "users" << "documents" << docs(BSON("_id" << 4 << "name" << "Dan"))));
    CHECK_EQ(sync.syncOnce(primary.client), 1LL);
    CHECK_EQ(secondary.dump("test", "users"), primary.dump("test", "users"));
}

void testApplyIsIdempotent() {
    Member primary(MemberState::kPrimary);
    writeVariety(primary);
    Member secondary(MemberState::kSecondary);
    const std::vector<BSONObj> entries = primary.oplog();
    auto opCtx = secondary.service.makeOperationContext();
    // Apply everything, then everything again from each of a few earlier points, as a secondary
    // that crashed before recording its progress would.
    for (std::size_t start : {std::size_t{0}, std::size_t{0}, entries.size() / 2, entries.size() - 1}) {
        for (std::size_t i = start; i < entries.size(); ++i) {
            CHECK(repl::applyOplogEntry(opCtx.get(), entries[i]).isOK());
        }
        CHECK_EQ(secondary.dump("test", "users"), primary.dump("test", "users"));
    }
    CHECK_EQ(secondary.oplog().size(), entries.size());
}

void testSecondaryRefusesWrites() {
    Member primary(MemberState::kPrimary);
    Member secondary(MemberState::kSecondary);
    CHECK_THROWS_CODE(secondary.run("test", BSON("insert" << "c" << "documents" << docs(BSON("_id" << 1)))),
                      ErrorCodes::NotWritablePrimary);
    CHECK_THROWS_CODE(secondary.run("test", BSON("drop" << "c")), ErrorCodes::NotWritablePrimary);
    CHECK_THROWS_CODE(secondary.run("test", BSON("dropDatabase" << 1)), ErrorCodes::NotWritablePrimary);
    // Its own local database stays writable; reads work.
    secondary.run("local", BSON("insert" << "notes" << "documents" << docs(BSON("_id" << 1))));
    CHECK_EQ(secondary.findAll("local", "notes").size(), 1u);
    // Nobody writes to an oplog by hand.
    CHECK_THROWS_CODE(primary.run("local", BSON("insert" << "oplog.rs" << "documents" << docs(BSON("_id" << 1)))),
                      ErrorCodes::InvalidNamespace);

    const BSONObj hello = secondary.run("admin", BSON("hello" << 1));
    CHECK(!hello["isWritablePrimary"].trueValue());
    CHECK(hello["secondary"].trueValue());
    CHECK_EQ(hello["setName"].str(), std::string("rs0"));
    CHECK(primary.run("admin", BSON("hello" << 1))["isWritablePrimary"].trueValue());
    CHECK_EQ(primary.run("admin", BSON("replSetGetStatus" << 1))["stateStr"].str(), std::string("PRIMARY"));
    CHECK_EQ(secondary.run("admin", BSON("replSetGetStatus" << 1))["myState"].numberInt(), 2);
}

void testConcurrentWritersAndSync() {
    Member primary(MemberState::kPrimary);
    Member secondary(MemberState::kSecondary);
    constexpr int kWriters = 4;
    constexpr int kDocs = 150;
    std::atomic<int> running{kWriters};
    std::vector<std::thread> writers;
    for (int writer = 0; writer < kWriters; ++writer) {
        writers.emplace_back([&primary, &running, writer] {
            DBDirectClient client(&primary.service);
            const std::string collection = "c" + std::to_string(writer);
            for (int i = 0; i < kDocs; ++i) {
                client.runCommandChecked("test", BSON("insert" << collection << "documents" << docs(BSON("_id" << i))));
                if (i % 5 == 0) {
                    client.runCommandChecked(
                        "test", BSON("update" << collection << "updates"
                                              << BSON_ARRAY(BSON("q" << BSON("_id" << i) << "u"
                                                                     << BSON("$set" << BSON("seen" << true))))));
                }
            }
            --running;
        });
    }
    repl::BackgroundSync sync(&secondary.service, nullptr, std::chrono::milliseconds(10));
    // Syncing while the writes happen: every batch must end at a consistent point.
    while (running.load() > 0) {
        sync.syncOnce(primary.client);
    }
    for (auto& thread : writers) {
        thread.join();
    }
    sync.syncOnce(primary.client);

    for (int writer = 0; writer < kWriters; ++writer) {
        const std::string collection = "c" + std::to_string(writer);
        CHECK_EQ(secondary.findAll("test", collection).size(), static_cast<std::size_t>(kDocs));
        CHECK_EQ(secondary.dump("test", collection), primary.dump("test", collection));
    }
    const std::vector<BSONObj> entries = primary.oplog();
    CHECK_EQ(secondary.oplog().size(), entries.size());
    // In _id order (the sort) the timestamps increase; the natural order is the same.
    for (std::size_t i = 1; i < entries.size(); ++i) {
        CHECK(entries[i - 1]["ts"].timestamp() < entries[i]["ts"].timestamp());
    }
}

class TempDir {
public:
    TempDir() : path_(fs::temp_directory_path() / ("minimongo-repl-" + std::to_string(std::random_device()()))) {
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

void testSecondaryResumesAfterRestart() {
    TempDir dir;
    Member primary(MemberState::kPrimary);
    const auto insertRange = [&](int from, int to) {
        for (int i = from; i < to; ++i) {
            primary.run("test", BSON("insert" << "c" << "documents" << docs(BSON("_id" << i))));
        }
    };
    insertRange(0, 20);
    {
        Member secondary(std::make_unique<DurableKVEngine>(dir.path()), MemberState::kSecondary);
        repl::BackgroundSync sync(&secondary.service, nullptr, std::chrono::milliseconds(10));
        CHECK_EQ(sync.syncOnce(primary.client), 21LL);  // The create and 20 inserts.
    }
    insertRange(20, 30);
    Member secondary(std::make_unique<DurableKVEngine>(dir.path()), MemberState::kSecondary);
    repl::BackgroundSync sync(&secondary.service, nullptr, std::chrono::milliseconds(10));
    // It continues after the last entry in its own (recovered) oplog.
    CHECK_EQ(sync.syncOnce(primary.client), 10LL);
    CHECK_EQ(secondary.findAll("test", "c").size(), 30u);
}

void testBackgroundThread() {
    Member primary(MemberState::kPrimary);
    Member secondary(MemberState::kSecondary);
    repl::BackgroundSync sync(
        &secondary.service, [&primary] { return std::make_unique<DBDirectClient>(&primary.service); },
        std::chrono::milliseconds(5));
    sync.start();
    primary.run("test", BSON("insert" << "c" << "documents" << docs(BSON("_id" << 1))));
    for (int attempt = 0; attempt < 2'000 && secondary.findAll("test", "c").empty(); ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    sync.shutdown();
    CHECK_EQ(secondary.findAll("test", "c").size(), 1u);
}

} // namespace

int main() {
    testWritesProduceOplogEntries();
    testStandaloneHasNoOplog();
    testRolledBackWriteIsNeverVisible();
    testSecondaryCatchesUp();
    testApplyIsIdempotent();
    testSecondaryRefusesWrites();
    testConcurrentWritersAndSync();
    testSecondaryResumesAfterRestart();
    testBackgroundThread();
    return testing::report("replication");
}
