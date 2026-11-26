#include "mongo/db/dbhelpers.h"

#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/catalog/create_collection.h"
#include "mongo/db/db_raii.h"
#include "mongo/db/matcher/expression_parser.h"
#include "mongo/db/ops/insert.h"
#include "mongo/db/query/canonical_query.h"
#include "mongo/db/query/get_executor.h"
#include "mongo/db/storage/write_unit_of_work.h"

namespace mongo {

StatusWith<std::vector<BSONObj>> Helpers::find(OperationContext* opCtx,
                                               const NamespaceString& nss,
                                               const BSONObj& filter,
                                               long long limit) {
    FindCommandRequest request;
    request.nss = nss;
    request.filter = filter;
    if (limit > 0) {
        request.limit = limit;
    }
    auto query = CanonicalQuery::canonicalize(std::move(request));
    if (!query.isOK()) {
        return query.getStatus();
    }
    AutoGetCollection autoCollection(opCtx, nss, MODE_IS);
    const Collection* collection = autoCollection.getCollection();
    std::vector<BSONObj> docs;
    try {
        auto executor = getExecutorFind(opCtx, collection, std::move(query).getValue());
        BSONObj doc;
        while (executor->getNext(&doc) == PlanExecutor::ADVANCED) {
            docs.push_back(doc);
        }
    } catch (const DBException& exception) {
        return exception.toStatus();
    }
    return docs;
}

StatusWith<BSONObj> Helpers::insert(OperationContext* opCtx, const NamespaceString& nss, const BSONObj& doc) {
    auto fixed = fixDocumentForInsert(doc);
    if (!fixed.isOK()) {
        return fixed.getStatus();
    }
    const BSONObj toInsert = fixed.getValue();

    {
        // The common case: the collection exists and only it is locked, so inserts into other
        // collections of the database run in parallel.
        AutoGetCollection autoCollection(opCtx, nss, MODE_IX);
        if (Collection* collection = autoCollection.getCollection()) {
            WriteUnitOfWork wuow(opCtx);
            auto inserted = collection->insertDocument(opCtx, toInsert);
            if (!inserted.isOK()) {
                return inserted.getStatus();
            }
            wuow.commit();
            return toInsert;
        }
    }

    // Creating the collection needs the database in MODE_X. An IX lock cannot be upgraded, so it
    // was released above and another operation may have created the collection meanwhile.
    Lock::DBLock dbLock(opCtx, nss.db(), MODE_X);
    WriteUnitOfWork wuow(opCtx);
    CollectionCatalog* catalog = CollectionCatalog::get(opCtx);
    Collection* collection = catalog->lookupCollectionByNamespace(nss);
    if (!collection) {
        // Inserting into a missing collection creates it; if the insert fails, so does the create.
        if (Status status = createCollection(opCtx, nss); !status.isOK()) {
            return status;
        }
        collection = catalog->lookupCollectionByNamespace(nss);
    }
    auto inserted = collection->insertDocument(opCtx, toInsert);
    if (!inserted.isOK()) {
        return inserted.getStatus();
    }
    wuow.commit();
    return toInsert;
}

std::vector<BSONObj> Helpers::findAll(OperationContext* opCtx, const NamespaceString& nss) {
    std::vector<BSONObj> docs;
    AutoGetCollection autoCollection(opCtx, nss, MODE_IS);
    const Collection* collection = autoCollection.getCollection();
    if (!collection) {
        return docs;
    }
    auto cursor = collection->getCursor(opCtx);
    while (auto record = cursor->next()) {
        docs.push_back(record->data.toBson());
    }
    return docs;
}

std::optional<BSONObj> Helpers::findById(OperationContext* opCtx,
                                         const NamespaceString& nss,
                                         const BSONElement& id) {
    AutoGetCollection autoCollection(opCtx, nss, MODE_IS);
    const Collection* collection = autoCollection.getCollection();
    if (!collection) {
        return std::nullopt;
    }
    const auto recordId = collection->findRecordIdById(opCtx, id);
    if (!recordId) {
        return std::nullopt;
    }
    return collection->docFor(opCtx, *recordId);
}

long long Helpers::deleteById(OperationContext* opCtx, const NamespaceString& nss, const BSONElement& id) {
    AutoGetCollection autoCollection(opCtx, nss, MODE_IX);
    Collection* collection = autoCollection.getCollection();
    if (!collection) {
        return 0;
    }
    const auto recordId = collection->findRecordIdById(opCtx, id);
    if (!recordId) {
        return 0;
    }
    WriteUnitOfWork wuow(opCtx);
    collection->deleteDocument(opCtx, *recordId);
    wuow.commit();
    return 1;
}

long long Helpers::count(OperationContext* opCtx, const NamespaceString& nss) {
    AutoGetCollection autoCollection(opCtx, nss, MODE_IS);
    const Collection* collection = autoCollection.getCollection();
    return collection ? collection->numRecords(opCtx) : 0;
}

} // namespace mongo
