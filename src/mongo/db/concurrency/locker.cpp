#include "mongo/db/concurrency/locker.h"

#include <atomic>

#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

std::atomic<LockerId> nextLockerId{1};

} // namespace

ResourceId resourceIdForDatabase(std::string_view db) {
    return ResourceId(ResourceType::kDatabase, std::string(db));
}

ResourceId resourceIdForCollection(const NamespaceString& nss) {
    return ResourceId(ResourceType::kCollection, nss.ns());
}

Locker::Locker(LockManager* lockManager) : lockManager_(lockManager), id_(nextLockerId++) {}

Locker::~Locker() {
    // Locks are only taken through RAII guards, which release them before the operation ends.
    invariant(held_.empty());
}

void Locker::lock(const ResourceId& resource, LockMode mode) {
    invariant(mode != MODE_NONE);
    const auto it = held_.find(resource);
    if (it != held_.end()) {
        massert(ErrorCodes::InternalError,
                std::string("lock upgrade from ") + modeName(it->second.mode) + " to " + modeName(mode) + " on " +
                    resource.toString() + " is not supported",
                isModeCovered(mode, it->second.mode));
        ++it->second.count;
        return;
    }
    // Locking a coarser resource after a finer one could deadlock with an operation that
    // follows the hierarchy.
    massert(ErrorCodes::InternalError,
            "cannot lock " + resource.toString() + " while holding " + held_.rbegin()->first.toString(),
            held_.empty() || held_.rbegin()->first.type() <= resource.type());

    if (lockManager_) {
        std::optional<std::chrono::steady_clock::time_point> deadline;
        if (maxLockTimeout_) {
            deadline = std::chrono::steady_clock::now() + *maxLockTimeout_;
        }
        switch (lockManager_->lock(resource, mode, id_, deadline)) {
            case LockManager::LockResult::kGranted:
                break;
            case LockManager::LockResult::kGrantedAfterWait:
                ++numWaits_;
                break;
            case LockManager::LockResult::kTimeout:
                uasserted(ErrorCodes::LockTimeout,
                          std::string("Unable to acquire ") + modeName(mode) + " lock on '" + resource.toString() +
                              "' within " + std::to_string(maxLockTimeout_->count()) + "ms");
        }
    }
    held_.emplace(resource, HeldLock{mode, 1});
}

void Locker::unlock(const ResourceId& resource) {
    const auto it = held_.find(resource);
    invariant(it != held_.end());
    if (--it->second.count > 0) {
        return;
    }
    held_.erase(it);
    if (lockManager_) {
        lockManager_->unlock(resource, id_);
    }
}

LockMode Locker::getLockMode(const ResourceId& resource) const {
    const auto it = held_.find(resource);
    return it == held_.end() ? MODE_NONE : it->second.mode;
}

bool Locker::isDbLockedForMode(std::string_view db, LockMode mode) const {
    const LockMode globalMode = getLockMode(ResourceId::global());
    if (globalMode == MODE_X || (globalMode == MODE_S && isSharedLockMode(mode))) {
        return true;
    }
    return isModeCovered(mode, getLockMode(resourceIdForDatabase(db)));
}

bool Locker::isCollectionLockedForMode(const NamespaceString& nss, LockMode mode) const {
    const LockMode globalMode = getLockMode(ResourceId::global());
    if (globalMode == MODE_X || (globalMode == MODE_S && isSharedLockMode(mode))) {
        return true;
    }
    switch (getLockMode(resourceIdForDatabase(nss.db()))) {
        case MODE_NONE:
            return false;
        case MODE_X:
            return true;
        case MODE_S:
            return isSharedLockMode(mode);
        case MODE_IS:
        case MODE_IX:
            return isModeCovered(mode, getLockMode(resourceIdForCollection(nss)));
        case kLockModesCount:
            break;
    }
    return false;
}

bool Locker::canSaveLockState() const {
    for (const auto& [resource, lock] : held_) {
        if (lock.count > 1) {
            return false;
        }
    }
    return true;
}

void Locker::saveLockStateAndUnlock(LockSnapshot* snapshot) {
    invariant(canSaveLockState());
    snapshot->locks.clear();
    for (const auto& [resource, lock] : held_) {
        snapshot->locks.emplace_back(resource, lock.mode);
    }
    // Finest first, the reverse of acquisition.
    for (auto it = snapshot->locks.rbegin(); it != snapshot->locks.rend(); ++it) {
        unlock(it->first);
    }
}

void Locker::restoreLockState(const LockSnapshot& snapshot) {
    invariant(held_.empty());
    // The RAII guards of the caller will release these locks, so a partial restore is not an
    // option: wait without a timeout.
    const auto timeout = std::exchange(maxLockTimeout_, std::nullopt);
    for (const auto& [resource, mode] : snapshot.locks) {
        lock(resource, mode);
    }
    maxLockTimeout_ = timeout;
}

} // namespace mongo
