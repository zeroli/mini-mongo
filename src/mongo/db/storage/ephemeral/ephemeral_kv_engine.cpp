#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"

#include "mongo/util/assert_util.h"

namespace mongo {

std::unique_ptr<RecoveryUnit> EphemeralKVEngine::newRecoveryUnit() {
    return std::make_unique<RecoveryUnit>();
}

Status EphemeralKVEngine::createRecordStore(OperationContext* opCtx, std::string_view ident) {
    invariant(opCtx->recoveryUnit()->inUnitOfWork());
    if (recordStores_.find(ident) != recordStores_.end()) {
        return Status(ErrorCodes::NamespaceExists, "ident already exists: " + std::string(ident));
    }
    std::string name(ident);
    recordStores_.emplace(name, std::make_unique<EphemeralRecordStore>(name));
    opCtx->recoveryUnit()->onRollback([this, name] { recordStores_.erase(name); });
    return Status::OK();
}

RecordStore* EphemeralKVEngine::getRecordStore(std::string_view ident) {
    const auto it = recordStores_.find(ident);
    return it == recordStores_.end() ? nullptr : it->second.get();
}

Status EphemeralKVEngine::dropIdent(OperationContext* opCtx, std::string_view ident) {
    invariant(opCtx->recoveryUnit()->inUnitOfWork());
    if (recordStores_.find(ident) == recordStores_.end()) {
        return Status(ErrorCodes::NoSuchKey, "ident not found: " + std::string(ident));
    }
    std::string name(ident);
    opCtx->recoveryUnit()->onCommit([this, name] { recordStores_.erase(name); });
    return Status::OK();
}

std::vector<std::string> EphemeralKVEngine::getAllIdents() const {
    std::vector<std::string> idents;
    for (const auto& [ident, store] : recordStores_) {
        idents.push_back(ident);
    }
    return idents;
}

} // namespace mongo
