#include "mongo/db/catalog/collection.h"

#include <atomic>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

std::atomic<long long> nextCollectionUuid{1};

Status duplicateKeyError(const NamespaceString& nss, const BSONElement& id) {
    BSONObjBuilder key;
    key.appendAs(id, "_id");
    return Status(ErrorCodes::DuplicateKey,
                  "E11000 duplicate key error collection: " + nss.ns() +
                      " index: _id_ dup key: " + key.obj().toString());
}

} // namespace

Collection::Collection(NamespaceString nss, RecordStore* recordStore)
    : nss_(std::move(nss)), uuid_(nextCollectionUuid++), recordStore_(recordStore) {}

StatusWith<RecordId> Collection::insertDocument(OperationContext* opCtx, const BSONObj& doc) {
    const BSONElement id = doc.firstElement();
    invariant(id.fieldNameStringData() == "_id");
    if (findRecordIdById(opCtx, id)) {
        return duplicateKeyError(nss_, id);
    }
    return recordStore_->insertRecord(opCtx, doc.objdata(), doc.objsize());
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
    return recordStore_->updateRecord(opCtx, id, newDoc.objdata(), newDoc.objsize());
}

void Collection::deleteDocument(OperationContext* opCtx, const RecordId& id) {
    recordStore_->deleteRecord(opCtx, id);
}

BSONObj Collection::docFor(OperationContext* opCtx, const RecordId& id) const {
    return recordStore_->dataFor(opCtx, id).toBson();
}

std::optional<RecordId> Collection::findRecordIdById(OperationContext* opCtx,
                                                     const BSONElement& id) const {
    auto cursor = recordStore_->getCursor(opCtx);
    while (auto record = cursor->next()) {
        const BSONObj doc = record->data.toBson();
        // 1, 1.0 and NumberLong(1) are the same _id, just as they are the same index key.
        if (doc.firstElement().woCompare(id, false) == 0) {
            return record->id;
        }
    }
    return std::nullopt;
}

} // namespace mongo
