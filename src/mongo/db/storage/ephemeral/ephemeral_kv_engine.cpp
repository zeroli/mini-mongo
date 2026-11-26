#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"

#include <algorithm>

#include "mongo/util/assert_util.h"

namespace mongo {

std::unique_ptr<RecoveryUnit> EphemeralKVEngine::newRecoveryUnit() {
    return std::make_unique<RecoveryUnit>();
}

std::unique_ptr<EphemeralRecordStore> EphemeralKVEngine::makeRecordStore(const std::string& ident) {
    return std::make_unique<EphemeralRecordStore>(ident);
}

std::unique_ptr<EphemeralSortedDataInterface> EphemeralKVEngine::makeSortedDataInterface(const std::string& ident,
                                                                                         Ordering ordering,
                                                                                         bool unique) {
    return std::make_unique<EphemeralSortedDataInterface>(ident, ordering, unique);
}

bool EphemeralKVEngine::hasIdent(std::string_view ident) const {
    return recordStores_.find(ident) != recordStores_.end() ||
        sortedDataInterfaces_.find(ident) != sortedDataInterfaces_.end();
}

Status EphemeralKVEngine::createRecordStore(OperationContext* opCtx, std::string_view ident) {
    invariant(opCtx->recoveryUnit()->inUnitOfWork());
    std::lock_guard<std::mutex> guard(mutex_);
    if (hasIdent(ident)) {
        return Status(ErrorCodes::NamespaceExists, "ident already exists: " + std::string(ident));
    }
    std::string name(ident);
    recordStores_.emplace(name, makeRecordStore(name));
    opCtx->recoveryUnit()->onRollback([this, name] {
        std::lock_guard<std::mutex> rollbackGuard(mutex_);
        recordStores_.erase(name);
    });
    return Status::OK();
}

RecordStore* EphemeralKVEngine::getRecordStore(std::string_view ident) {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto it = recordStores_.find(ident);
    return it == recordStores_.end() ? nullptr : it->second.get();
}

Status EphemeralKVEngine::createSortedDataInterface(OperationContext* opCtx,
                                                    std::string_view ident,
                                                    Ordering ordering,
                                                    bool unique) {
    invariant(opCtx->recoveryUnit()->inUnitOfWork());
    std::lock_guard<std::mutex> guard(mutex_);
    if (hasIdent(ident)) {
        return Status(ErrorCodes::NamespaceExists, "ident already exists: " + std::string(ident));
    }
    std::string name(ident);
    sortedDataInterfaces_.emplace(name, makeSortedDataInterface(name, ordering, unique));
    opCtx->recoveryUnit()->onRollback([this, name] {
        std::lock_guard<std::mutex> rollbackGuard(mutex_);
        sortedDataInterfaces_.erase(name);
    });
    return Status::OK();
}

SortedDataInterface* EphemeralKVEngine::getSortedDataInterface(std::string_view ident) {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto it = sortedDataInterfaces_.find(ident);
    return it == sortedDataInterfaces_.end() ? nullptr : it->second.get();
}

Status EphemeralKVEngine::dropIdent(OperationContext* opCtx, std::string_view ident) {
    invariant(opCtx->recoveryUnit()->inUnitOfWork());
    std::lock_guard<std::mutex> guard(mutex_);
    if (!hasIdent(ident)) {
        return Status(ErrorCodes::NoSuchKey, "ident not found: " + std::string(ident));
    }
    std::string name(ident);
    opCtx->recoveryUnit()->onCommit([this, name] {
        std::lock_guard<std::mutex> commitGuard(mutex_);
        recordStores_.erase(name);
        sortedDataInterfaces_.erase(name);
    });
    return Status::OK();
}

std::vector<std::string> EphemeralKVEngine::getAllIdents() const {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<std::string> idents;
    for (const auto& [ident, store] : recordStores_) {
        idents.push_back(ident);
    }
    for (const auto& [ident, index] : sortedDataInterfaces_) {
        idents.push_back(ident);
    }
    std::sort(idents.begin(), idents.end());
    return idents;
}

} // namespace mongo
