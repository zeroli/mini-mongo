#pragma once

#include "mongo/db/catalog/collection.h"
#include "mongo/db/concurrency/d_concurrency.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/operation_context.h"

namespace mongo {

// Locks a collection and looks it up, the usual first line of a command (src/mongo/db/db_raii.h):
//
//     AutoGetCollection autoColl(opCtx, nss, MODE_IS);   // Global IS, Database IS, Collection IS
//     const Collection* collection = autoColl.getCollection();
//
// The Collection* is valid as long as the object lives.
class AutoGetCollection {
public:
    AutoGetCollection(OperationContext* opCtx, const NamespaceString& nss, LockMode mode);

    AutoGetCollection(const AutoGetCollection&) = delete;
    AutoGetCollection& operator=(const AutoGetCollection&) = delete;

    // nullptr if the collection does not exist.
    Collection* getCollection() const {
        return collection_;
    }

private:
    Lock::DBLock dbLock_;
    Lock::CollectionLock collectionLock_;
    Collection* collection_;
};

} // namespace mongo
