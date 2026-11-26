#pragma once

#include <memory>

#include "mongo/db/storage/recovery_unit.h"

namespace mongo {

class ServiceContext;

// State of one database operation (a command, a query, ...). MongoDB's OperationContext also
// carries the client, deadline, kill state and lock state; mini-mongo adds those when needed.
class OperationContext {
public:
    explicit OperationContext(std::unique_ptr<RecoveryUnit> recoveryUnit)
        : recoveryUnit_(std::move(recoveryUnit)) {}

    OperationContext(ServiceContext* serviceContext, std::unique_ptr<RecoveryUnit> recoveryUnit)
        : serviceContext_(serviceContext), recoveryUnit_(std::move(recoveryUnit)) {}

    OperationContext(const OperationContext&) = delete;
    OperationContext& operator=(const OperationContext&) = delete;

    // nullptr for storage-only tests that run without a server.
    ServiceContext* getServiceContext() const {
        return serviceContext_;
    }

    RecoveryUnit* recoveryUnit() const {
        return recoveryUnit_.get();
    }

private:
    ServiceContext* serviceContext_ = nullptr;
    std::unique_ptr<RecoveryUnit> recoveryUnit_;
};

} // namespace mongo
