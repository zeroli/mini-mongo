#include "mongo/db/operation_context.h"

#include "mongo/db/service_context.h"

namespace mongo {

OperationContext::OperationContext(ServiceContext* serviceContext, std::unique_ptr<RecoveryUnit> recoveryUnit)
    : serviceContext_(serviceContext), locker_(serviceContext->getLockManager()), recoveryUnit_(std::move(recoveryUnit)) {}

} // namespace mongo
