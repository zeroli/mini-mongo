#pragma once

#include <map>
#include <optional>
#include <string>

#include "mongo/base/status.h"
#include "mongo/db/index/btree_key_generator.h"
#include "mongo/db/index/index_descriptor.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/storage/sorted_data_interface.h"

namespace mongo {

// The distinct keys of one document: KeyString (without RecordId) -> BSON key. Keeping it
// ordered by KeyString drops keys that only differ in BSON type, like 1 and 1.0 in {a: [1, 1.0]}.
using KeyStringSet = std::map<std::string, BSONObj>;

// Connects a document-level index definition to its storage: turns documents into keys with
// BtreeKeyGenerator and writes them as KeyStrings into a SortedDataInterface.
class IndexAccessMethod {
public:
    IndexAccessMethod(NamespaceString nss, const IndexDescriptor* descriptor, SortedDataInterface* sorted);

    // May throw CannotIndexParallelArrays. `multikeyPaths` is optional.
    KeyStringSet getKeys(const BSONObj& doc, MultikeyPaths* multikeyPaths) const;

    // For a unique index: DuplicateKey if another record already has one of `keys`.
    Status checkDuplicates(OperationContext* opCtx, const KeyStringSet& keys, const RecordId& recordId) const;

    void insertKeys(OperationContext* opCtx, const KeyStringSet& keys, const RecordId& recordId);
    void removeKeys(OperationContext* opCtx, const KeyStringSet& keys, const RecordId& recordId);

    // The record whose key equals `key` ({"": value, ...}); meant for unique indexes.
    std::optional<RecordId> findSingle(OperationContext* opCtx, const BSONObj& key) const;

    SortedDataInterface* getSortedDataInterface() const {
        return sorted_;
    }

    // "E11000 duplicate key error collection: test.c index: a_1 dup key: { a: 1 }".
    Status buildDupKeyErrorStatus(const BSONObj& key) const;

private:
    NamespaceString nss_;
    const IndexDescriptor* descriptor_;
    SortedDataInterface* sorted_;
    BtreeKeyGenerator keyGenerator_;
};

} // namespace mongo
