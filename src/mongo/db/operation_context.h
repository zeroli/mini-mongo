#pragma once

#include <memory>

#include "mongo/db/storage/recovery_unit.h"

namespace mongo {

// State of one database operation (a command, a query, ...). MongoDB's OperationContext also
// carries the client, deadline, kill state and lock state; mini-mongo adds those when needed.
class OperationContext {
public:
    explicit OperationContext(std::unique_ptr<RecoveryUnit> recoveryUnit)
        : recoveryUnit_(std::move(recoveryUnit)) {}

    OperationContext(const OperationContext&) = delete;
    OperationContext& operator=(const OperationContext&) = delete;

    RecoveryUnit* recoveryUnit() const {
        return recoveryUnit_.get();
    }

private:
    std::unique_ptr<RecoveryUnit> recoveryUnit_;
};

} // namespace mongo
