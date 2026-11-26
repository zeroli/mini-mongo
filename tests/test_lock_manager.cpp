#include <atomic>
#include <chrono>
#include <future>
#include <thread>
#include <vector>

#include "check.hpp"
#include "mongo/db/concurrency/d_concurrency.h"
#include "mongo/db/concurrency/lock_manager.h"
#include "mongo/db/concurrency/locker.h"
#include "mongo/db/db_raii.h"
#include "mongo/db/service_context.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"
#include "mongo/util/assert_util.h"

using namespace mongo;

namespace {

using std::chrono::milliseconds;

const ResourceId kResource(ResourceType::kCollection, "test.c");

std::optional<std::chrono::steady_clock::time_point> in(milliseconds timeout) {
    return std::chrono::steady_clock::now() + timeout;
}

// Number of requests queued on kResource.
std::size_t numPending(const LockManager& manager) {
    for (const auto& info : manager.getLockInfo()) {
        if (info.resource == kResource) {
            return info.pending.size();
        }
    }
    return 0;
}

// Waits (up to 5s) until `count` requests are queued, so tests do not depend on thread timing.
bool waitForPending(const LockManager& manager, std::size_t count) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (numPending(manager) != count) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(milliseconds(1));
    }
    return true;
}

void testConflictTable() {
    // Rows: requested, columns: granted IS, IX, S, X (true = conflict).
    const LockMode modes[] = {MODE_IS, MODE_IX, MODE_S, MODE_X};
    const bool expected[4][4] = {
        {false, false, false, true},
        {false, false, true, true},
        {false, true, false, true},
        {true, true, true, true},
    };
    for (int requested = 0; requested < 4; ++requested) {
        for (int granted = 0; granted < 4; ++granted) {
            CHECK_EQ(conflicts(modes[requested], modes[granted]), expected[requested][granted]);
        }
    }
}

void testCoverage() {
    CHECK(isModeCovered(MODE_IS, MODE_IS));
    CHECK(isModeCovered(MODE_IS, MODE_IX));
    CHECK(isModeCovered(MODE_IS, MODE_S));
    CHECK(isModeCovered(MODE_S, MODE_X));
    CHECK(isModeCovered(MODE_IX, MODE_X));
    CHECK(!isModeCovered(MODE_IX, MODE_IS));
    CHECK(!isModeCovered(MODE_X, MODE_S));
    // S does not cover IX and IX does not cover S: neither is stronger.
    CHECK(!isModeCovered(MODE_IX, MODE_S));
    CHECK(!isModeCovered(MODE_S, MODE_IX));
    CHECK(isSharedLockMode(MODE_IS));
    CHECK(isSharedLockMode(MODE_S));
    CHECK(!isSharedLockMode(MODE_IX));
    CHECK_EQ(std::string(modeName(MODE_IX)), "IX");
    CHECK_EQ(std::string(legacyModeName(MODE_X)), "W");
}

void testResourceId() {
    CHECK_EQ(ResourceId::global().toString(), "{Global}");
    CHECK_EQ(resourceIdForDatabase("test").toString(), "{Database: test}");
    CHECK_EQ(resourceIdForCollection(NamespaceString("test.c")).toString(), "{Collection: test.c}");
    // Type first: every database sorts before every collection.
    CHECK(ResourceId::global() < resourceIdForDatabase("zzz"));
    CHECK(resourceIdForDatabase("zzz") < resourceIdForCollection(NamespaceString("aaa.b")));
}

void testCompatibleModesShare() {
    LockManager manager;
    CHECK(manager.lock(kResource, MODE_S, 1, std::nullopt) == LockManager::LockResult::kGranted);
    CHECK(manager.lock(kResource, MODE_IS, 2, std::nullopt) == LockManager::LockResult::kGranted);
    CHECK(manager.lock(kResource, MODE_S, 3, std::nullopt) == LockManager::LockResult::kGranted);
    const auto info = manager.getLockInfo();
    CHECK_EQ(info.size(), 1u);
    CHECK_EQ(info[0].granted.size(), 3u);
    manager.unlock(kResource, 1);
    manager.unlock(kResource, 2);
    manager.unlock(kResource, 3);
    // Unused resources disappear.
    CHECK(manager.getLockInfo().empty());
}

void testExclusiveWaits() {
    LockManager manager;
    manager.lock(kResource, MODE_S, 1, std::nullopt);
    auto writer = std::async(std::launch::async, [&] { return manager.lock(kResource, MODE_X, 2, std::nullopt); });
    CHECK(waitForPending(manager, 1));
    manager.unlock(kResource, 1);
    CHECK(writer.get() == LockManager::LockResult::kGrantedAfterWait);
    manager.unlock(kResource, 2);
}

void testFifoPreventsWriterStarvation() {
    LockManager manager;
    manager.lock(kResource, MODE_S, 1, std::nullopt);
    auto writer = std::async(std::launch::async, [&] { return manager.lock(kResource, MODE_X, 2, std::nullopt); });
    CHECK(waitForPending(manager, 1));
    // S is compatible with the granted S, but queues behind the waiting X.
    auto reader = std::async(std::launch::async, [&] { return manager.lock(kResource, MODE_S, 3, std::nullopt); });
    CHECK(waitForPending(manager, 2));

    manager.unlock(kResource, 1);
    CHECK(writer.get() == LockManager::LockResult::kGrantedAfterWait);
    CHECK_EQ(numPending(manager), 1u);
    manager.unlock(kResource, 2);
    CHECK(reader.get() == LockManager::LockResult::kGrantedAfterWait);
    manager.unlock(kResource, 3);
}

void testTimeoutWithdrawsRequest() {
    LockManager manager;
    manager.lock(kResource, MODE_S, 1, std::nullopt);
    CHECK(manager.lock(kResource, MODE_X, 2, in(milliseconds(30))) == LockManager::LockResult::kTimeout);
    CHECK_EQ(numPending(manager), 0u);
    // With the X request gone, a new reader is not stuck behind it.
    CHECK(manager.lock(kResource, MODE_S, 3, in(milliseconds(30))) == LockManager::LockResult::kGranted);
    manager.unlock(kResource, 1);
    manager.unlock(kResource, 3);
}

void testExclusiveLockProtectsCounter() {
    LockManager manager;
    long long counter = 0;  // Not atomic: only the X lock protects it.
    std::vector<std::thread> threads;
    for (LockerId id = 1; id <= 8; ++id) {
        threads.emplace_back([&manager, &counter, id] {
            for (int i = 0; i < 2'000; ++i) {
                manager.lock(kResource, MODE_X, id, std::nullopt);
                ++counter;
                manager.unlock(kResource, id);
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    CHECK_EQ(counter, 16'000LL);
}

void testLockerRecursion() {
    Locker locker(nullptr);
    const ResourceId db = resourceIdForDatabase("test");
    locker.lock(ResourceId::global(), MODE_IX);
    locker.lock(db, MODE_X);
    locker.lock(db, MODE_IS);  // Covered by X.
    CHECK_EQ(locker.getLockMode(db), MODE_X);
    CHECK(!locker.canSaveLockState());
    locker.unlock(db);
    CHECK_EQ(locker.getLockMode(db), MODE_X);
    CHECK(locker.canSaveLockState());
    locker.unlock(db);
    CHECK_EQ(locker.getLockMode(db), MODE_NONE);
    locker.unlock(ResourceId::global());
    CHECK(!locker.isLocked());
}

void testLockerRejectsUpgradeAndHierarchyViolation() {
    Locker locker(nullptr);
    const ResourceId db = resourceIdForDatabase("test");
    locker.lock(ResourceId::global(), MODE_IS);
    locker.lock(db, MODE_IS);
    CHECK_THROWS_CODE(locker.lock(db, MODE_X), ErrorCodes::InternalError);
    const ResourceId collection = resourceIdForCollection(NamespaceString("test.c"));
    locker.lock(collection, MODE_S);
    CHECK_THROWS_CODE(locker.lock(resourceIdForDatabase("other"), MODE_IS), ErrorCodes::InternalError);
    locker.unlock(collection);
    locker.unlock(db);
    locker.unlock(ResourceId::global());
}

struct Server {
    ServiceContext service{std::make_unique<EphemeralKVEngine>()};
};

void testDBLockTakesGlobalIntent() {
    Server server;
    auto opCtx = server.service.makeOperationContext();
    Locker* locker = opCtx->lockState();
    {
        Lock::DBLock dbLock(opCtx.get(), "test", MODE_S);
        CHECK_EQ(locker->getLockMode(ResourceId::global()), MODE_IS);
        CHECK(locker->isDbLockedForMode("test", MODE_IS));
        CHECK(!locker->isDbLockedForMode("test", MODE_IX));
        CHECK(locker->isCollectionLockedForMode(NamespaceString("test.c"), MODE_IS));
        CHECK(!locker->isDbLockedForMode("other", MODE_IS));
    }
    {
        Lock::DBLock dbLock(opCtx.get(), "test", MODE_X);
        CHECK_EQ(locker->getLockMode(ResourceId::global()), MODE_IX);
        CHECK(locker->isCollectionLockedForMode(NamespaceString("test.c"), MODE_X));
    }
    CHECK(!locker->isLocked());
}

void testCollectionLockWithoutDocLocking() {
    Server server;
    auto opCtx = server.service.makeOperationContext();
    Locker* locker = opCtx->lockState();
    const NamespaceString nss("test.c");
    {
        AutoGetCollection autoCollection(opCtx.get(), nss, MODE_IS);
        CHECK_EQ(locker->getLockMode(resourceIdForDatabase("test")), MODE_IS);
        // The ephemeral engine has no document-level locking: IS becomes S.
        CHECK_EQ(locker->getLockMode(resourceIdForCollection(nss)), MODE_S);
        CHECK(locker->isCollectionLockedForMode(nss, MODE_IS));
        CHECK(!locker->isCollectionLockedForMode(nss, MODE_IX));
        CHECK(autoCollection.getCollection() == nullptr);
    }
    {
        AutoGetCollection autoCollection(opCtx.get(), nss, MODE_IX);
        CHECK_EQ(locker->getLockMode(resourceIdForDatabase("test")), MODE_IX);
        CHECK_EQ(locker->getLockMode(resourceIdForCollection(nss)), MODE_X);
    }
}

void testOperationsConflictOnlyWhereTheyShould() {
    Server server;
    auto writer = server.service.makeOperationContext();
    auto other = server.service.makeOperationContext();
    other->lockState()->setMaxLockTimeout(milliseconds(30));
    {
        AutoGetCollection autoCollection(writer.get(), NamespaceString("test.a"), MODE_IX);
        // Another collection of the same database: only intent locks meet, which are compatible.
        { AutoGetCollection otherCollection(other.get(), NamespaceString("test.b"), MODE_IX); }
        // The same collection: X against S.
        CHECK_THROWS_CODE(AutoGetCollection(other.get(), NamespaceString("test.a"), MODE_IS), ErrorCodes::LockTimeout);
        // The whole database: X against IX.
        CHECK_THROWS_CODE(Lock::DBLock(other.get(), "test", MODE_X), ErrorCodes::LockTimeout);
        // Another database is independent.
        { Lock::DBLock otherDb(other.get(), "other", MODE_X); }
        CHECK(!other->lockState()->isLocked());
    }
    CHECK_EQ(other->lockState()->numWaits(), 0LL);

    // Readers of one collection share it.
    auto reader = server.service.makeOperationContext();
    AutoGetCollection first(reader.get(), NamespaceString("test.a"), MODE_IS);
    { AutoGetCollection second(other.get(), NamespaceString("test.a"), MODE_IS); }
}

void testSaveAndRestoreLockState() {
    Server server;
    auto reader = server.service.makeOperationContext();
    auto writer = server.service.makeOperationContext();
    writer->lockState()->setMaxLockTimeout(milliseconds(1'000));
    const NamespaceString nss("test.c");
    Locker* locker = reader->lockState();

    AutoGetCollection autoCollection(reader.get(), nss, MODE_IS);
    Locker::LockSnapshot snapshot;
    locker->saveLockStateAndUnlock(&snapshot);
    CHECK(!locker->isLocked());
    CHECK_EQ(snapshot.locks.size(), 3u);
    { AutoGetCollection write(writer.get(), nss, MODE_IX); }
    CHECK_EQ(writer->lockState()->numWaits(), 0LL);
    locker->restoreLockState(snapshot);
    CHECK_EQ(locker->getLockMode(resourceIdForCollection(nss)), MODE_S);
    CHECK_EQ(locker->getLockMode(ResourceId::global()), MODE_IS);
}

} // namespace

int main() {
    testConflictTable();
    testCoverage();
    testResourceId();
    testCompatibleModesShare();
    testExclusiveWaits();
    testFifoPreventsWriterStarvation();
    testTimeoutWithdrawsRequest();
    testExclusiveLockProtectsCounter();
    testLockerRecursion();
    testLockerRejectsUpgradeAndHierarchyViolation();
    testDBLockTakesGlobalIntent();
    testCollectionLockWithoutDocLocking();
    testOperationsConflictOnlyWhereTheyShould();
    testSaveAndRestoreLockState();
    return testing::report("lock manager");
}
