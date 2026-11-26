#include "mongo/db/catalog/create_indexes.h"

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/catalog/create_collection.h"
#include "mongo/db/catalog/index_key_validate.h"
#include "mongo/db/concurrency/d_concurrency.h"
#include "mongo/db/storage/write_unit_of_work.h"

namespace mongo {

StatusWith<BSONObj> createIndexes(OperationContext* opCtx,
                                  const NamespaceString& nss,
                                  const std::vector<BSONObj>& specs) {
    if (specs.empty()) {
        return Status(ErrorCodes::BadValue, "Must specify at least one index to create");
    }
    std::vector<BSONObj> validated;
    for (const BSONObj& spec : specs) {
        auto normalized = index_key_validate::validateIndexSpec(spec);
        if (!normalized.isOK()) {
            return normalized.getStatus();
        }
        validated.push_back(normalized.getValue());
    }

    // A foreground index build, as in MongoDB before 4.2: the database is locked exclusively
    // while the index is built, so no query sees a half-built index.
    Lock::DBLock dbLock(opCtx, nss.db(), MODE_X);
    WriteUnitOfWork wuow(opCtx);
    CollectionCatalog* catalog = CollectionCatalog::get(opCtx);
    Collection* collection = catalog->lookupCollectionByNamespace(nss);
    const bool createdCollection = collection == nullptr;
    if (createdCollection) {
        if (Status status = createCollection(opCtx, nss); !status.isOK()) {
            return status;
        }
        collection = catalog->lookupCollectionByNamespace(nss);
    }

    IndexCatalog* indexCatalog = collection->getIndexCatalog();
    const int numIndexesBefore = indexCatalog->numIndexes();
    for (const BSONObj& spec : validated) {
        const Status conflict = indexCatalog->checkSpecAgainstExisting(spec);
        if (conflict.code() == ErrorCodes::IndexAlreadyExists) {
            continue;
        }
        if (!conflict.isOK()) {
            return conflict;
        }
        if (Status status = indexCatalog->createIndex(opCtx, spec); !status.isOK()) {
            return status;
        }
    }
    const int numIndexesAfter = indexCatalog->numIndexes();
    wuow.commit();

    BSONObjBuilder reply;
    if (numIndexesAfter == numIndexesBefore) {
        reply.append("numIndexesBefore", numIndexesBefore);
        reply.append("numIndexesAfter", numIndexesAfter);
        reply.append("note", "all indexes already exist");
    } else {
        reply.append("createdCollectionAutomatically", createdCollection);
        reply.append("numIndexesBefore", numIndexesBefore);
        reply.append("numIndexesAfter", numIndexesAfter);
    }
    reply.append("ok", 1);
    return reply.obj();
}

namespace {

Status dropIndexByName(OperationContext* opCtx, IndexCatalog* indexCatalog, const std::string& name) {
    if (name == IndexDescriptor::kIdIndexName) {
        return Status(ErrorCodes::InvalidOptions, "cannot drop _id index");
    }
    return indexCatalog->dropIndex(opCtx, name);
}

} // namespace

StatusWith<BSONObj> dropIndexes(OperationContext* opCtx, const NamespaceString& nss, const BSONElement& index) {
    Lock::DBLock dbLock(opCtx, nss.db(), MODE_X);
    Collection* collection = CollectionCatalog::get(opCtx)->lookupCollectionByNamespace(nss);
    if (!collection) {
        return Status(ErrorCodes::NamespaceNotFound, "ns not found " + nss.ns());
    }
    IndexCatalog* indexCatalog = collection->getIndexCatalog();
    const int numIndexesBefore = indexCatalog->numIndexes();

    BSONObjBuilder reply;
    reply.append("nIndexesWas", numIndexesBefore);

    WriteUnitOfWork wuow(opCtx);
    if (index.type() == String && index.valueStringData() == "*") {
        for (const IndexCatalogEntry* entry : indexCatalog->getEntries()) {
            if (!entry->descriptor()->isIdIndex()) {
                if (Status status = indexCatalog->dropIndex(opCtx, entry->descriptor()->indexName()); !status.isOK()) {
                    return status;
                }
            }
        }
        reply.append("msg", "non-_id indexes dropped for collection");
    } else if (index.type() == String) {
        if (Status status = dropIndexByName(opCtx, indexCatalog, index.str()); !status.isOK()) {
            return status;
        }
    } else if (index.type() == Array) {
        for (const BSONElement& name : index.embeddedObject()) {
            if (name.type() != String) {
                return Status(ErrorCodes::TypeMismatch, "dropIndexes: index names must be strings");
            }
            if (Status status = dropIndexByName(opCtx, indexCatalog, name.str()); !status.isOK()) {
                return status;
            }
        }
    } else if (index.type() == Object) {
        const BSONObj keyPattern = index.embeddedObject();
        const auto found = indexCatalog->findIndexesByKeyPattern(keyPattern);
        if (found.empty()) {
            return Status(ErrorCodes::IndexNotFound, "can't find index with key: " + keyPattern.toString());
        }
        if (Status status = dropIndexByName(opCtx, indexCatalog, found.front()->descriptor()->indexName());
            !status.isOK()) {
            return status;
        }
    } else {
        return Status(ErrorCodes::TypeMismatch,
                      std::string("dropIndexes: index must be a string, an array of strings or an object, not ") +
                          typeName(index.type()));
    }
    wuow.commit();
    reply.append("ok", 1);
    return reply.obj();
}

} // namespace mongo
