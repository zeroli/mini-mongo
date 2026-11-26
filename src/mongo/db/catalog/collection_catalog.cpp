#include "mongo/db/catalog/collection_catalog.h"

#include "mongo/db/service_context.h"
#include "mongo/util/assert_util.h"

namespace mongo {

CollectionCatalog* CollectionCatalog::get(OperationContext* opCtx) {
    invariant(opCtx->getServiceContext());
    return opCtx->getServiceContext()->getCollectionCatalog();
}

Collection* CollectionCatalog::lookupCollectionByNamespace(const NamespaceString& nss) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto it = collections_.find(nss);
    return it == collections_.end() ? nullptr : it->second.get();
}

void CollectionCatalog::registerCollection(OperationContext* opCtx,
                                           std::shared_ptr<Collection> collection) {
    const NamespaceString nss = collection->ns();
    std::lock_guard<std::mutex> guard(mutex_);
    invariant(collections_.find(nss) == collections_.end());
    collections_.emplace(nss, std::move(collection));
    opCtx->recoveryUnit()->onRollback([this, nss] {
        std::lock_guard<std::mutex> rollbackGuard(mutex_);
        collections_.erase(nss);
    });
}

void CollectionCatalog::deregisterCollection(OperationContext* opCtx, const NamespaceString& nss) {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto it = collections_.find(nss);
    invariant(it != collections_.end());
    std::shared_ptr<Collection> removed = std::move(it->second);
    collections_.erase(it);
    opCtx->recoveryUnit()->onRollback([this, nss, removed] {
        std::lock_guard<std::mutex> rollbackGuard(mutex_);
        collections_.emplace(nss, removed);
    });
}

std::vector<std::string> CollectionCatalog::getAllDbNames() const {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<std::string> names;
    for (const auto& [nss, collection] : collections_) {
        // The map is sorted by "db.coll", so equal databases are adjacent.
        if (names.empty() || names.back() != nss.db()) {
            names.emplace_back(nss.db());
        }
    }
    return names;
}

std::vector<NamespaceString> CollectionCatalog::getAllCollectionNamesFromDb(std::string_view db) const {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<NamespaceString> names;
    for (const auto& [nss, collection] : collections_) {
        if (nss.db() == db) {
            names.push_back(nss);
        }
    }
    return names;
}

} // namespace mongo
