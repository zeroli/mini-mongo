#include "mongo/db/concurrency/d_concurrency.h"

#include "mongo/db/service_context.h"
#include "mongo/util/assert_util.h"

namespace mongo {

Lock::GlobalLock::GlobalLock(OperationContext* opCtx, LockMode mode) : locker_(opCtx->lockState()) {
    locker_->lock(ResourceId::global(), mode);
}

Lock::GlobalLock::~GlobalLock() {
    locker_->unlock(ResourceId::global());
}

Lock::DBLock::DBLock(OperationContext* opCtx, std::string_view db, LockMode mode)
    : globalLock_(opCtx, isSharedLockMode(mode) ? MODE_IS : MODE_IX),
      locker_(opCtx->lockState()),
      resource_(resourceIdForDatabase(db)) {
    locker_->lock(resource_, mode);
}

Lock::DBLock::~DBLock() {
    locker_->unlock(resource_);
}

namespace {

LockMode effectiveCollectionMode(OperationContext* opCtx, LockMode mode) {
    const ServiceContext* service = opCtx->getServiceContext();
    if (service && service->getStorageEngine()->supportsDocLocking()) {
        return mode;
    }
    switch (mode) {
        case MODE_IS:
            return MODE_S;
        case MODE_IX:
            return MODE_X;
        default:
            return mode;
    }
}

} // namespace

Lock::CollectionLock::CollectionLock(OperationContext* opCtx, const NamespaceString& nss, LockMode mode)
    : locker_(opCtx->lockState()), resource_(resourceIdForCollection(nss)) {
    invariant(locker_->isDbLockedForMode(nss.db(), isSharedLockMode(mode) ? MODE_IS : MODE_IX));
    locker_->lock(resource_, effectiveCollectionMode(opCtx, mode));
}

Lock::CollectionLock::~CollectionLock() {
    locker_->unlock(resource_);
}

} // namespace mongo
