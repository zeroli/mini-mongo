#pragma once

#include <memory>
#include <optional>

#include "mongo/base/status.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/operation_context.h"
#include "mongo/db/record_id.h"
#include "mongo/db/storage/record_store.h"

namespace mongo {

// A collection of BSON documents on top of one RecordStore. Adds what the storage layer does not
// know about: BSON, _id uniqueness and the 16MB document limit. All writes must happen inside a
// WriteUnitOfWork.
class Collection {
public:
    Collection(NamespaceString nss, RecordStore* recordStore);

    const NamespaceString& ns() const {
        return nss_;
    }

    // Unique per collection instance, like MongoDB's collection UUID: a collection that is dropped
    // and recreated under the same name gets a new id, so long-lived cursors can detect it.
    long long uuid() const {
        return uuid_;
    }

    RecordStore* getRecordStore() const {
        return recordStore_;
    }

    long long numRecords(OperationContext* opCtx) const {
        return recordStore_->numRecords(opCtx);
    }

    long long dataSize(OperationContext* opCtx) const {
        return recordStore_->dataSize(opCtx);
    }

    // Inserts a document whose first field is _id (see fixDocumentForInsert).
    // Fails with DuplicateKey if another document has an equal _id.
    StatusWith<RecordId> insertDocument(OperationContext* opCtx, const BSONObj& doc);

    // Replaces a document; the _id must not change.
    Status updateDocument(OperationContext* opCtx, const RecordId& id, const BSONObj& newDoc);

    void deleteDocument(OperationContext* opCtx, const RecordId& id);

    // The document must exist. The result shares the storage buffer and stays valid on its own.
    BSONObj docFor(OperationContext* opCtx, const RecordId& id) const;

    // Linear scan; Step 10 replaces this with a lookup in the _id index.
    std::optional<RecordId> findRecordIdById(OperationContext* opCtx, const BSONElement& id) const;

    std::unique_ptr<SeekableRecordCursor> getCursor(OperationContext* opCtx, bool forward = true) const {
        return recordStore_->getCursor(opCtx, forward);
    }

private:
    NamespaceString nss_;
    long long uuid_;
    RecordStore* recordStore_;
};

} // namespace mongo
