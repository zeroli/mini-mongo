#pragma once

#include <string>
#include <string_view>

#include "mongo/db/concurrency/locker.h"
#include "mongo/db/namespace_string.h"
#include "mongo/db/operation_context.h"

namespace mongo {

// RAII lock guards in MongoDB's style (src/mongo/db/concurrency/d_concurrency.h). Each guard takes
// the intent locks above its resource itself, so the hierarchy is always respected:
//
//     Lock::DBLock dbLock(opCtx, "test", MODE_IX);                 // Global IX, then {Database: test} IX
//     Lock::CollectionLock collLock(opCtx, nss, MODE_IX);          // {Collection: test.c} IX (or X)
class Lock {
public:
    class GlobalLock {
    public:
        GlobalLock(OperationContext* opCtx, LockMode mode);
        ~GlobalLock();

        GlobalLock(const GlobalLock&) = delete;
        GlobalLock& operator=(const GlobalLock&) = delete;

    private:
        Locker* locker_;
    };

    // Also takes the global lock: IS for reads (IS/S), IX for writes (IX/X).
    class DBLock {
    public:
        DBLock(OperationContext* opCtx, std::string_view db, LockMode mode);
        ~DBLock();

        DBLock(const DBLock&) = delete;
        DBLock& operator=(const DBLock&) = delete;

    private:
        GlobalLock globalLock_;
        Locker* locker_;
        ResourceId resource_;
    };

    // The database must already be locked in an intent mode (or covered by a stronger lock).
    // Without document-level locking in the storage engine, IS becomes S and IX becomes X:
    // readers of one collection run in parallel, writers take turns.
    class CollectionLock {
    public:
        CollectionLock(OperationContext* opCtx, const NamespaceString& nss, LockMode mode);
        ~CollectionLock();

        CollectionLock(const CollectionLock&) = delete;
        CollectionLock& operator=(const CollectionLock&) = delete;

    private:
        Locker* locker_;
        ResourceId resource_;
    };
};

} // namespace mongo
