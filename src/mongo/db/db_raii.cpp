#include "mongo/db/db_raii.h"

#include "mongo/db/catalog/collection_catalog.h"

namespace mongo {

AutoGetCollection::AutoGetCollection(OperationContext* opCtx, const NamespaceString& nss, LockMode mode)
    : dbLock_(opCtx, nss.db(), isSharedLockMode(mode) ? MODE_IS : MODE_IX),
      collectionLock_(opCtx, nss, mode),
      collection_(CollectionCatalog::get(opCtx)->lookupCollectionByNamespace(nss)) {}

} // namespace mongo
