#include "mongo/db/catalog/create_collection.h"

#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/concurrency/d_concurrency.h"
#include "mongo/db/ops/insert.h"
#include "mongo/db/repl/oplog.h"
#include "mongo/db/service_context.h"
#include "mongo/db/storage/write_unit_of_work.h"

namespace mongo {

Status createCollection(OperationContext* opCtx, const NamespaceString& nss) {
    if (Status status = userAllowedCreateNS(nss); !status.isOK()) {
        return status;
    }
    // Changing the set of collections of a database takes the database exclusively.
    Lock::DBLock dbLock(opCtx, nss.db(), MODE_X);
    CollectionCatalog* catalog = CollectionCatalog::get(opCtx);
    if (catalog->lookupCollectionByNamespace(nss)) {
        return Status(ErrorCodes::NamespaceExists, "Collection " + nss.ns() + " already exists.");
    }

    ServiceContext* service = opCtx->getServiceContext();
    KVEngine* engine = service->getStorageEngine();
    const std::string ident = service->newCollectionIdent();

    WriteUnitOfWork wuow(opCtx);
    if (Status status = engine->createRecordStore(opCtx, ident); !status.isOK()) {
        return status;
    }
    auto collection = std::make_shared<Collection>(nss, engine->getRecordStore(ident));
    Collection* registered = collection.get();
    // Register first: rollbacks run in reverse, so the index rollback runs while the collection
    // is still alive.
    catalog->registerCollection(opCtx, std::move(collection));
    service->getDurableCatalog()->addCollection(opCtx, nss, ident);
    repl::OpObserver::onCreateCollection(opCtx, nss);
    if (Status status = registered->getIndexCatalog()->createIndex(opCtx, IndexDescriptor::idIndexSpec());
        !status.isOK()) {
        return status;
    }
    wuow.commit();
    return Status::OK();
}

Status dropCollection(OperationContext* opCtx, const NamespaceString& nss) {
    // Nobody else holds even an intent lock on the database, so no query is using the collection
    // (yielded queries notice the drop when they restore).
    Lock::DBLock dbLock(opCtx, nss.db(), MODE_X);
    CollectionCatalog* catalog = CollectionCatalog::get(opCtx);
    Collection* collection = catalog->lookupCollectionByNamespace(nss);
    if (!collection) {
        return Status(ErrorCodes::NamespaceNotFound, "ns not found: " + nss.ns());
    }
    const std::string ident = collection->getRecordStore()->ident();
    KVEngine* engine = opCtx->getServiceContext()->getStorageEngine();

    WriteUnitOfWork wuow(opCtx);
    // The tables themselves go away only when the unit of work commits.
    for (const IndexCatalogEntry* index : collection->getIndexCatalog()->getEntries()) {
        if (Status status = engine->dropIdent(opCtx, index->accessMethod()->getSortedDataInterface()->ident());
            !status.isOK()) {
            return status;
        }
    }
    if (Status status = engine->dropIdent(opCtx, ident); !status.isOK()) {
        return status;
    }
    catalog->deregisterCollection(opCtx, nss);
    opCtx->getServiceContext()->getDurableCatalog()->removeCollection(opCtx, nss);
    repl::OpObserver::onDropCollection(opCtx, nss);
    wuow.commit();
    return Status::OK();
}

Status dropDatabase(OperationContext* opCtx, std::string_view db) {
    Lock::DBLock dbLock(opCtx, db, MODE_X);
    WriteUnitOfWork wuow(opCtx);
    for (const NamespaceString& nss : CollectionCatalog::get(opCtx)->getAllCollectionNamesFromDb(db)) {
        if (Status status = dropCollection(opCtx, nss); !status.isOK()) {
            return status;
        }
    }
    wuow.commit();
    return Status::OK();
}

} // namespace mongo
