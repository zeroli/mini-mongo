#pragma once

#include <memory>
#include <string>
#include <vector>

#include "mongo/base/status.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/db/index/index_access_method.h"
#include "mongo/db/index/index_descriptor.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/operation_context.h"
#include "mongo/db/storage/record_store.h"

namespace mongo {

// One index of a collection: its definition, its access method and whether some document made
// it multikey. Never moves in memory, since the access method points at the descriptor.
class IndexCatalogEntry {
public:
    IndexCatalogEntry(const NamespaceString& nss, BSONObj spec, SortedDataInterface* sorted);

    IndexCatalogEntry(const IndexCatalogEntry&) = delete;
    IndexCatalogEntry& operator=(const IndexCatalogEntry&) = delete;

    const IndexDescriptor* descriptor() const {
        return &descriptor_;
    }

    IndexAccessMethod* accessMethod() {
        return &accessMethod_;
    }

    const IndexAccessMethod* accessMethod() const {
        return &accessMethod_;
    }

    // Once multikey, always multikey: like MongoDB, deleting the array documents does not reset it.
    bool isMultikey() const {
        return multikey_;
    }

    const MultikeyPaths& getMultikeyPaths() const {
        return multikeyPaths_;
    }

    // Merges the array components seen in one document.
    void setMultikey(const MultikeyPaths& paths);

private:
    IndexDescriptor descriptor_;
    IndexAccessMethod accessMethod_;
    bool multikey_ = false;
    MultikeyPaths multikeyPaths_;
};

// The indexes of one collection. Every document write goes through here so that the indexes
// always agree with the documents. Changes to the set of indexes are transactional like those of
// the CollectionCatalog.
class IndexCatalog {
public:
    IndexCatalog(NamespaceString nss, RecordStore* recordStore) : nss_(std::move(nss)), recordStore_(recordStore) {}

    // OK if `spec` (validated) can be created. IndexAlreadyExists if an identical index exists;
    // IndexKeySpecsConflict / IndexOptionsConflict if it clashes with an existing one by name or key.
    Status checkSpecAgainstExisting(const BSONObj& spec) const;

    // Creates the index table and fills it with the keys of every existing document. Fails, and
    // leaves nothing behind, if a document cannot be indexed or violates uniqueness.
    Status createIndex(OperationContext* opCtx, const BSONObj& spec);

    Status dropIndex(OperationContext* opCtx, const std::string& name);

    // At startup: registers an index whose table already exists, as listed in the durable catalog.
    void addExistingIndex(OperationContext* opCtx, const BSONObj& spec, SortedDataInterface* sorted);

    const IndexCatalogEntry* findIndexByName(std::string_view name) const;
    std::vector<const IndexCatalogEntry*> findIndexesByKeyPattern(const BSONObj& keyPattern) const;
    const IndexCatalogEntry* findIdIndex() const;

    // In creation order; the _id index comes first.
    std::vector<const IndexCatalogEntry*> getEntries() const;

    int numIndexes() const {
        return static_cast<int>(entries_.size());
    }

    // Each of these either updates every index or, on error, none: all keys are computed and all
    // unique constraints checked before the first write.
    Status indexRecord(OperationContext* opCtx, const BSONObj& doc, const RecordId& recordId);
    Status updateRecord(OperationContext* opCtx, const BSONObj& oldDoc, const BSONObj& newDoc, const RecordId& recordId);
    void unindexRecord(OperationContext* opCtx, const BSONObj& doc, const RecordId& recordId);

private:
    NamespaceString nss_;
    RecordStore* recordStore_;
    std::vector<std::shared_ptr<IndexCatalogEntry>> entries_;
};

} // namespace mongo
