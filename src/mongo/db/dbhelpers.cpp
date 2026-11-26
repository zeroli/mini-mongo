#include "mongo/db/dbhelpers.h"

#include "mongo/db/catalog/collection_catalog.h"
#include "mongo/db/catalog/create_collection.h"
#include "mongo/db/matcher/expression_parser.h"
#include "mongo/db/ops/insert.h"
#include "mongo/db/storage/write_unit_of_work.h"

namespace mongo {

StatusWith<std::vector<BSONObj>> Helpers::find(OperationContext* opCtx,
                                               const NamespaceString& nss,
                                               const BSONObj& filter,
                                               long long limit) {
    auto parsed = MatchExpressionParser::parse(filter);
    if (!parsed.isOK()) {
        return parsed.getStatus();
    }
    const std::unique_ptr<MatchExpression> matcher = std::move(parsed).getValue();

    std::vector<BSONObj> docs;
    const Collection* collection = CollectionCatalog::get(opCtx)->lookupCollectionByNamespace(nss);
    if (!collection) {
        return docs;
    }
    auto cursor = collection->getCursor(opCtx);
    while (auto record = cursor->next()) {
        BSONObj doc = record->data.toBson();
        if (matcher->matchesBSON(doc)) {
            docs.push_back(std::move(doc));
            if (limit > 0 && static_cast<long long>(docs.size()) >= limit) {
                break;
            }
        }
    }
    return docs;
}

StatusWith<long long> Helpers::deleteMatching(OperationContext* opCtx,
                                              const NamespaceString& nss,
                                              const BSONObj& filter,
                                              bool justOne) {
    auto parsed = MatchExpressionParser::parse(filter);
    if (!parsed.isOK()) {
        return parsed.getStatus();
    }
    const std::unique_ptr<MatchExpression> matcher = std::move(parsed).getValue();

    Collection* collection = CollectionCatalog::get(opCtx)->lookupCollectionByNamespace(nss);
    if (!collection) {
        return 0LL;
    }
    // Collect first, then delete, so the scan never sees its own deletions.
    std::vector<RecordId> toDelete;
    auto cursor = collection->getCursor(opCtx);
    while (auto record = cursor->next()) {
        if (matcher->matchesBSON(record->data.toBson())) {
            toDelete.push_back(record->id);
            if (justOne) {
                break;
            }
        }
    }
    WriteUnitOfWork wuow(opCtx);
    for (const RecordId& id : toDelete) {
        collection->deleteDocument(opCtx, id);
    }
    wuow.commit();
    return static_cast<long long>(toDelete.size());
}

StatusWith<BSONObj> Helpers::insert(OperationContext* opCtx, const NamespaceString& nss, const BSONObj& doc) {
    auto fixed = fixDocumentForInsert(doc);
    if (!fixed.isOK()) {
        return fixed.getStatus();
    }
    const BSONObj toInsert = fixed.getValue();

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
    const Collection* collection = CollectionCatalog::get(opCtx)->lookupCollectionByNamespace(nss);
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
    const Collection* collection = CollectionCatalog::get(opCtx)->lookupCollectionByNamespace(nss);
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
    Collection* collection = CollectionCatalog::get(opCtx)->lookupCollectionByNamespace(nss);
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
    const Collection* collection = CollectionCatalog::get(opCtx)->lookupCollectionByNamespace(nss);
    return collection ? collection->numRecords(opCtx) : 0;
}

} // namespace mongo
