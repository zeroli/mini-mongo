#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/concurrency/lock_manager.h"
#include "mongo/db/cursor_manager.h"
#include "mongo/db/operation_context.h"
#include "mongo/db/repl/replication_coordinator.h"
#include "mongo/db/storage/durable_catalog.h"
#include "mongo/db/storage/kv/kv_engine.h"

namespace mongo {

// The process-wide server state: the storage engine, the collection catalog and the lock
// manager. Every OperationContext points back to it. Shared by all connection threads.
// MongoDB's lock manager is a process global; one per ServiceContext keeps tests independent.
class ServiceContext {
public:
    // Opens the durable catalog of the engine and registers every collection and index it lists,
    // so that a restarted server sees the data of the previous run.
    explicit ServiceContext(std::unique_ptr<KVEngine> storageEngine);

    ServiceContext(const ServiceContext&) = delete;
    ServiceContext& operator=(const ServiceContext&) = delete;

    KVEngine* getStorageEngine() const {
        return storageEngine_.get();
    }

    CollectionCatalog* getCollectionCatalog() {
        return &catalog_;
    }

    DurableCatalog* getDurableCatalog() {
        return durableCatalog_.get();
    }

    CursorManager* getCursorManager() {
        return &cursorManager_;
    }

    LockManager* getLockManager() {
        return &lockManager_;
    }

    repl::ReplicationCoordinator* getReplicationCoordinator() {
        return &replicationCoordinator_;
    }

    std::unique_ptr<OperationContext> makeOperationContext() {
        return std::make_unique<OperationContext>(this, storageEngine_->newRecoveryUnit());
    }

    // A fresh storage table name. Idents are decoupled from namespaces so that renaming a
    // collection never moves data.
    std::string newCollectionIdent() {
        return "collection-" + std::to_string(nextIdent_++);
    }

    std::string newIndexIdent() {
        return "index-" + std::to_string(nextIdent_++);
    }

    // Takes a storage engine checkpoint under a global S lock, which waits for running writes
    // and keeps new ones out meanwhile.
    void checkpoint();

    // Asks the server to stop. Only sets a flag, so it is safe to call from a signal handler.
    void requestShutdown() {
        shutdownRequested_.store(true);
    }

    bool isShutdownRequested() const {
        return shutdownRequested_.load();
    }

    // Blocks until requestShutdown() is called.
    void waitForShutdown() const {
        while (!isShutdownRequested()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

private:
    LockManager lockManager_;
    std::unique_ptr<KVEngine> storageEngine_;
    std::unique_ptr<DurableCatalog> durableCatalog_;
    CollectionCatalog catalog_;
    repl::ReplicationCoordinator replicationCoordinator_;
    // Declared after the catalog so that open cursors are destroyed before the collections they read.
    CursorManager cursorManager_;
    std::atomic<long long> nextIdent_{0};
    std::atomic<bool> shutdownRequested_{false};
};

} // namespace mongo
