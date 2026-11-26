#pragma once

#include "mongo/db/operation_context.h"

namespace mongo {

// RAII scope for a storage transaction:
//     WriteUnitOfWork wuow(opCtx);
//     recordStore->insertRecord(opCtx, ...);
//     index->insert(opCtx, ...);
//     wuow.commit();   // Without this, the destructor rolls everything back.
//
// Units of work nest: only the outermost one talks to the RecoveryUnit, so a helper can open
// its own WriteUnitOfWork without knowing whether its caller already has one. An inner unit that
// is not committed is expected to be unwinding because of an exception, which then aborts the
// outer unit as well.
class WriteUnitOfWork {
public:
    explicit WriteUnitOfWork(OperationContext* opCtx);
    ~WriteUnitOfWork();

    WriteUnitOfWork(const WriteUnitOfWork&) = delete;
    WriteUnitOfWork& operator=(const WriteUnitOfWork&) = delete;

    void commit();

private:
    OperationContext* opCtx_;
    bool toplevel_;
    bool committed_ = false;
};

} // namespace mongo
