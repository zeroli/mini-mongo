#pragma once

#include <memory>

#include "mongo/db/concurrency/locker.h"
#include "mongo/db/storage/recovery_unit.h"

namespace mongo {

class ServiceContext;

// State of one database operation (a command, a query, ...): its storage transaction and its
// locks. MongoDB's OperationContext also carries the client, deadline and kill state.
class OperationContext {
public:
    // Without a ServiceContext; the locker conflicts with nothing.
    explicit OperationContext(std::unique_ptr<RecoveryUnit> recoveryUnit)
        : locker_(nullptr), recoveryUnit_(std::move(recoveryUnit)) {}

    // Locks through the ServiceContext's LockManager.
    OperationContext(ServiceContext* serviceContext, std::unique_ptr<RecoveryUnit> recoveryUnit);

    OperationContext(const OperationContext&) = delete;
    OperationContext& operator=(const OperationContext&) = delete;

    // nullptr for storage-only tests that run without a server.
    ServiceContext* getServiceContext() const {
        return serviceContext_;
    }

    RecoveryUnit* recoveryUnit() const {
        return recoveryUnit_.get();
    }

    Locker* lockState() {
        return &locker_;
    }

    // False while a secondary applies oplog entries: those writes must not produce new entries.
    bool writesAreReplicated() const {
        return writesAreReplicated_;
    }

    void setReplicatedWrites(bool replicated) {
        writesAreReplicated_ = replicated;
    }

private:
    ServiceContext* serviceContext_ = nullptr;
    Locker locker_;
    // Destroyed first: an unfinished unit of work rolls back while the locks are still held.
    std::unique_ptr<RecoveryUnit> recoveryUnit_;
    bool writesAreReplicated_ = true;
};

} // namespace mongo
