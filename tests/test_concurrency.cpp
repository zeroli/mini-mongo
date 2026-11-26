#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/catalog/create_collection.h"
#include "mongo/db/cursor_manager.h"
#include "mongo/db/db_raii.h"
#include "mongo/db/dbdirectclient.h"
#include "mongo/db/dbhelpers.h"
#include "mongo/db/query/find.h"
#include "mongo/db/query/get_executor.h"
#include "mongo/db/query/query_knobs.h"
#include "mongo/db/service_context.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"

using namespace mongo;

namespace {

using std::chrono::milliseconds;

const NamespaceString kNss("test.c");

struct Server {
    ServiceContext service{std::make_unique<EphemeralKVEngine>()};

    explicit Server(int numDocs) {
        auto opCtx = service.makeOperationContext();
        for (int i = 0; i < numDocs; ++i) {
            uassertStatusOK(Helpers::insert(opCtx.get(), kNss, BSON("_id" << i)));
        }
    }
};

// Sets internalQueryExecYieldIterations for the lifetime of the object.
class YieldIterations {
public:
    explicit YieldIterations(int iterations) : saved_(internalQueryExecYieldIterations.exchange(iterations)) {}
    ~YieldIterations() {
        internalQueryExecYieldIterations.store(saved_);
    }

private:
    int saved_;
};

std::unique_ptr<PlanExecutor> makeCollectionScan(OperationContext* opCtx, const Collection* collection) {
    FindCommandRequest request;
    request.nss = kNss;
    return getExecutorFind(opCtx, collection, uassertStatusOK(CanonicalQuery::canonicalize(request)));
}

void testQueryYieldsToWriter() {
    Server server(100);
    YieldIterations yieldIterations(10);
    auto reader = server.service.makeOperationContext();
    AutoGetCollection autoCollection(reader.get(), kNss, MODE_IS);
    auto executor = makeCollectionScan(reader.get(), autoCollection.getCollection());

    long long writerWaits = -1;
    executor->setOnYieldForTest([&] {
        if (writerWaits >= 0) {
            return;
        }
        // The reader released its S lock, so the writer gets X at once.
        auto writer = server.service.makeOperationContext();
        writer->lockState()->setMaxLockTimeout(milliseconds(1'000));
        uassertStatusOK(Helpers::insert(writer.get(), kNss, BSON("_id" << 1'000)));
        writerWaits = writer->lockState()->numWaits();
    });

    int numDocs = 0;
    BSONObj doc;
    while (executor->getNext(&doc) == PlanExecutor::ADVANCED) {
        ++numDocs;
    }
    CHECK_EQ(writerWaits, 0LL);
    CHECK(executor->numYields() >= 9);
    // No snapshot isolation: the scan also returns the document inserted during the yield.
    CHECK_EQ(numDocs, 101);
}

void testDropDuringYieldKillsQuery() {
    Server server(100);
    YieldIterations yieldIterations(10);
    auto reader = server.service.makeOperationContext();
    AutoGetCollection autoCollection(reader.get(), kNss, MODE_IS);
    auto executor = makeCollectionScan(reader.get(), autoCollection.getCollection());
    executor->setOnYieldForTest([&] {
        auto dropper = server.service.makeOperationContext();
        CHECK(dropCollection(dropper.get(), kNss).isOK());
    });
    BSONObj doc;
    CHECK_THROWS_CODE(
        while (executor->getNext(&doc) == PlanExecutor::ADVANCED) {}, ErrorCodes::QueryPlanKilled);
}

void testReaderBlocksWriterWithoutYield() {
    Server server(10);
    auto reader = server.service.makeOperationContext();
    AutoGetCollection autoCollection(reader.get(), kNss, MODE_IS);
    auto writer = server.service.makeOperationContext();
    writer->lockState()->setMaxLockTimeout(milliseconds(30));
    CHECK_THROWS_CODE(Helpers::insert(writer.get(), kNss, BSON("_id" << 100)), ErrorCodes::LockTimeout);
    // Another reader is fine.
    auto otherReader = server.service.makeOperationContext();
    otherReader->lockState()->setMaxLockTimeout(milliseconds(30));
    CHECK_EQ(Helpers::count(otherReader.get(), kNss), 10LL);
}

void testCursorPinning() {
    Server server(10);
    FindCommandRequest request;
    request.nss = kNss;
    request.batchSize = 2;
    auto opCtx = server.service.makeOperationContext();
    const long long cursorId = runFind(opCtx.get(), request).getValue().cursorId;
    CHECK(cursorId != 0);

    CursorManager* manager = server.service.getCursorManager();
    auto pin = manager->pinCursor(cursorId);
    CHECK_EQ(runGetMore(opCtx.get(), kNss, cursorId, 2).getStatus().code(), ErrorCodes::CursorInUse);
    CHECK_THROWS_CODE(manager->pinCursor(cursorId), ErrorCodes::CursorInUse);
    // Killing a pinned cursor only marks it; it goes away when the pin is released.
    CHECK(manager->killCursor(cursorId));
    CHECK_EQ(manager->numOpenCursors(), 1u);
    CHECK(!manager->killCursor(cursorId));
    pin.reset();
    CHECK_EQ(manager->numOpenCursors(), 0u);
    CHECK_EQ(runGetMore(opCtx.get(), kNss, cursorId, 2).getStatus().code(), ErrorCodes::CursorNotFound);
}

void testLockInfoCommand() {
    Server server(1);
    auto writer = server.service.makeOperationContext();
    auto writeLock = std::make_unique<AutoGetCollection>(writer.get(), kNss, MODE_IX);
    auto blockedRead = std::async(std::launch::async, [&] {
        auto reader = server.service.makeOperationContext();
        return Helpers::count(reader.get(), kNss);
    });

    DBDirectClient client(&server.service);
    std::string granted;
    std::string pending;
    // Wait until the reader is queued.
    for (int attempt = 0; attempt < 5'000 && pending.empty(); ++attempt) {
        const BSONObj reply = client.runCommandChecked("admin", BSON("lockInfo" << 1));
        for (const BSONElement& resource : reply["lockInfo"].embeddedObject()) {
            const BSONObj info = resource.embeddedObject();
            if (info["resourceId"].str() == "{Collection: test.c}") {
                granted = info["granted"].embeddedObject().firstElement().embeddedObject()["mode"].str();
                const BSONObj waiting = info["pending"].embeddedObject();
                if (!waiting.isEmpty()) {
                    pending = waiting.firstElement().embeddedObject()["mode"].str();
                }
            }
        }
        if (pending.empty()) {
            std::this_thread::sleep_for(milliseconds(1));
        }
    }
    CHECK_EQ(granted, "X");
    CHECK_EQ(pending, "S");
    writeLock.reset();
    CHECK_EQ(blockedRead.get(), 1LL);
}

// Many clients at once through the command layer: writers on two collections, readers with
// cursors, and a thread that keeps creating and dropping collections and indexes.
void testMixedWorkload() {
    Server server(0);
    YieldIterations yieldIterations(5);
    constexpr int kWriters = 4;
    constexpr int kDocsPerWriter = 150;
    std::atomic<int> writersRunning{kWriters};
    std::atomic<int> errors{0};

    const auto run = [&](DBDirectClient& client, std::string_view db, const BSONObj& command) {
        try {
            return client.runCommandChecked(db, command);
        } catch (const DBException& exception) {
            std::cerr << "unexpected error: " << exception.what() << " from " << command.toString() << '\n';
            ++errors;
            return BSONObj();
        }
    };

    std::vector<std::thread> threads;
    for (int writer = 0; writer < kWriters; ++writer) {
        threads.emplace_back([&, writer] {
            DBDirectClient client(&server.service);
            const std::string collection = "c" + std::to_string(writer % 2);
            for (int i = 0; i < kDocsPerWriter; ++i) {
                const int id = writer * 1'000 + i;
                run(client, "test",
                    BSON("insert" << collection << "documents" << BSON_ARRAY(BSON("_id" << id << "v" << i))));
                if (i % 10 == 0) {
                    run(client, "test",
                        BSON("update" << collection << "updates"
                                      << BSON_ARRAY(BSON("q" << BSON("_id" << id) << "u"
                                                             << BSON("$inc" << BSON("v" << 1))))));
                }
            }
            --writersRunning;
        });
    }
    for (int reader = 0; reader < 2; ++reader) {
        threads.emplace_back([&, reader] {
            DBDirectClient client(&server.service);
            const std::string collection = "c" + std::to_string(reader);
            while (writersRunning.load() > 0) {
                const BSONObj first = run(client, "test", BSON("find" << collection << "batchSize" << 5));
                long long cursorId = first.isEmpty() ? 0 : first["cursor"].embeddedObject()["id"].Long();
                while (cursorId != 0) {
                    const BSONObj more = run(client, "test",
                                             BSON("getMore" << cursorId << "collection" << collection << "batchSize" << 5));
                    cursorId = more.isEmpty() ? 0 : more["cursor"].embeddedObject()["id"].Long();
                }
                run(client, "test", BSON("count" << collection));
            }
        });
    }
    threads.emplace_back([&] {
        DBDirectClient client(&server.service);
        while (writersRunning.load() > 0) {
            run(client, "test", BSON("create" << "tmp"));
            run(client, "test", BSON("createIndexes" << "tmp" << "indexes"
                                                     << BSON_ARRAY(BSON("key" << BSON("v" << 1) << "name" << "v_1"))));
            run(client, "test", BSON("drop" << "tmp"));
            run(client, "other", BSON("insert" << "x" << "documents" << BSON_ARRAY(BSON("a" << 1))));
            run(client, "other", BSON("dropDatabase" << 1));
            run(client, "admin", BSON("listDatabases" << 1));
            run(client, "test", BSON("listCollections" << 1));
        }
    });
    for (auto& thread : threads) {
        thread.join();
    }

    CHECK_EQ(errors.load(), 0);
    auto opCtx = server.service.makeOperationContext();
    CHECK_EQ(Helpers::count(opCtx.get(), NamespaceString("test.c0")), 2LL * kDocsPerWriter);
    CHECK_EQ(Helpers::count(opCtx.get(), NamespaceString("test.c1")), 2LL * kDocsPerWriter);
    CHECK_EQ(Helpers::count(opCtx.get(), NamespaceString("test.tmp")), 0LL);
    CHECK(server.service.getLockManager()->getLockInfo().empty());
    CHECK_EQ(server.service.getCursorManager()->numOpenCursors(), 0u);
}

} // namespace

int main() {
    testQueryYieldsToWriter();
    testDropDuringYieldKillsQuery();
    testReaderBlocksWriterWithoutYield();
    testCursorPinning();
    testLockInfoCommand();
    testMixedWorkload();
    return testing::report("concurrency");
}
