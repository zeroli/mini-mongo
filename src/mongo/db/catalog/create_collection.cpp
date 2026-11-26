#include "mongo/db/catalog/create_collection.h"

#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/ops/insert.h"
#include "mongo/db/service_context.h"
#include "mongo/db/storage/write_unit_of_work.h"

namespace mongo {

Status createCollection(OperationContext* opCtx, const NamespaceString& nss) {
    if (Status status = userAllowedCreateNS(nss); !status.isOK()) {
        return status;
    }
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
    catalog->registerCollection(opCtx, std::make_shared<Collection>(nss, engine->getRecordStore(ident)));
    wuow.commit();
    return Status::OK();
}

Status dropCollection(OperationContext* opCtx, const NamespaceString& nss) {
    CollectionCatalog* catalog = CollectionCatalog::get(opCtx);
    Collection* collection = catalog->lookupCollectionByNamespace(nss);
    if (!collection) {
        return Status(ErrorCodes::NamespaceNotFound, "ns not found: " + nss.ns());
    }
    const std::string ident = collection->getRecordStore()->ident();

    WriteUnitOfWork wuow(opCtx);
    catalog->deregisterCollection(opCtx, nss);
    // The table itself goes away only when the unit of work commits.
    if (Status status = opCtx->getServiceContext()->getStorageEngine()->dropIdent(opCtx, ident);
        !status.isOK()) {
        return status;
    }
    wuow.commit();
    return Status::OK();
}

Status dropDatabase(OperationContext* opCtx, std::string_view db) {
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
