#include "mongo/db/catalog/collection.h"

#include <atomic>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/repl/oplog.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

std::atomic<long long> nextCollectionUuid{1};

} // namespace

Collection::Collection(NamespaceString nss, RecordStore* recordStore)
    : nss_(std::move(nss)), uuid_(nextCollectionUuid++), recordStore_(recordStore), indexCatalog_(nss_, recordStore) {}

StatusWith<RecordId> Collection::insertDocument(OperationContext* opCtx, const BSONObj& doc) {
    invariant(doc.firstElement().fieldNameStringData() == "_id");
    auto inserted = recordStore_->insertRecord(opCtx, doc.objdata(), doc.objsize());
    if (!inserted.isOK()) {
        return inserted.getStatus();
    }
    const RecordId id = inserted.getValue();
    if (Status status = indexCatalog_.indexRecord(opCtx, doc, id); !status.isOK()) {
        // Undo the record right away, so a caller that ignores the error and commits its unit of
        // work does not keep an unindexed document.
        recordStore_->deleteRecord(opCtx, id);
        return status;
    }
    repl::OpObserver::onInsert(opCtx, nss_, doc);
    return id;
}

Status Collection::updateDocument(OperationContext* opCtx, const RecordId& id, const BSONObj& newDoc) {
    const BSONObj oldDoc = docFor(opCtx, id);
    if (!newDoc["_id"].binaryEqualValues(oldDoc["_id"])) {
        return Status(ErrorCodes::ImmutableField,
                      "Performing an update on the path '_id' would modify the immutable field '_id'");
    }
    if (newDoc.objsize() > kBSONObjMaxUserSize) {
        return Status(ErrorCodes::BadValue, "Resulting document after update is larger than 16MB");
    }
    if (Status status = indexCatalog_.updateRecord(opCtx, oldDoc, newDoc, id); !status.isOK()) {
        return status;
    }
    if (Status status = recordStore_->updateRecord(opCtx, id, newDoc.objdata(), newDoc.objsize()); !status.isOK()) {
        return status;
    }
    repl::OpObserver::onUpdate(opCtx, nss_, newDoc);
    return Status::OK();
}

void Collection::deleteDocument(OperationContext* opCtx, const RecordId& id) {
    const BSONObj doc = docFor(opCtx, id);
    indexCatalog_.unindexRecord(opCtx, doc, id);
    recordStore_->deleteRecord(opCtx, id);
    repl::OpObserver::onDelete(opCtx, nss_, doc["_id"]);
}

BSONObj Collection::docFor(OperationContext* opCtx, const RecordId& id) const {
    return recordStore_->dataFor(opCtx, id).toBson();
}

std::optional<RecordId> Collection::findRecordIdById(OperationContext* opCtx, const BSONElement& id) const {
    const IndexCatalogEntry* idIndex = indexCatalog_.findIdIndex();
    invariant(idIndex);
    BSONObjBuilder key;
    key.appendAs(id, "");
    // The index compares like BSON, so 1, 1.0 and NumberLong(1) find the same document.
    return idIndex->accessMethod()->findSingle(opCtx, key.obj());
}

} // namespace mongo
