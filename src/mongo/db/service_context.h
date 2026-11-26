#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/cursor_manager.h"
#include "mongo/db/operation_context.h"
#include "mongo/db/storage/kv/kv_engine.h"

namespace mongo {

// The process-wide server state: the storage engine and the collection catalog. Every
// OperationContext points back to it.
class ServiceContext {
public:
    explicit ServiceContext(std::unique_ptr<KVEngine> storageEngine)
        : storageEngine_(std::move(storageEngine)) {}

    ServiceContext(const ServiceContext&) = delete;
    ServiceContext& operator=(const ServiceContext&) = delete;

    KVEngine* getStorageEngine() const {
        return storageEngine_.get();
    }

    CollectionCatalog* getCollectionCatalog() {
        return &catalog_;
    }

    CursorManager* getCursorManager() {
        return &cursorManager_;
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

    // Serializes every request: nothing below the command layer is thread-safe yet. This is the
    // "global lock" of early MongoDB versions; Step 15 replaces it with a LockManager.
    std::mutex& getGlobalMutex() {
        return globalMutex_;
    }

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
    std::unique_ptr<KVEngine> storageEngine_;
    CollectionCatalog catalog_;
    // Declared last so that open cursors are destroyed before the collections they read.
    CursorManager cursorManager_;
    long long nextIdent_ = 0;
    std::mutex globalMutex_;
    std::atomic<bool> shutdownRequested_{false};
};

} // namespace mongo
