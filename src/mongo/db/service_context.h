#pragma once

#include <memory>
#include <string>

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

private:
    std::unique_ptr<KVEngine> storageEngine_;
    CollectionCatalog catalog_;
    // Declared last so that open cursors are destroyed before the collections they read.
    CursorManager cursorManager_;
    long long nextIdent_ = 0;
};

} // namespace mongo
