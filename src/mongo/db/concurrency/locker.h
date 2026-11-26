#pragma once

#include <chrono>
#include <map>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "mongo/db/concurrency/lock_manager.h"
#include "mongo/db/namespace_string.h"

namespace mongo {

ResourceId resourceIdForDatabase(std::string_view db);
ResourceId resourceIdForCollection(const NamespaceString& nss);

// The locks of one operation, like MongoDB's LockerImpl. Every OperationContext has one.
//
// The Locker adds to the LockManager what is per operation:
//   - recursion: locking a resource again in a covered mode (e.g. IS while holding X) only counts;
//   - the hierarchy: global before database before collection; locking upwards is a bug;
//   - a lock timeout;
//   - releasing everything for a yield and taking it back afterwards.
class Locker {
public:
    // Without a LockManager the locker only tracks its locks; nothing can conflict. Storage-level
    // tests use this.
    explicit Locker(LockManager* lockManager);
    ~Locker();

    Locker(const Locker&) = delete;
    Locker& operator=(const Locker&) = delete;

    LockerId getId() const {
        return id_;
    }

    // Waits for the lock. Throws LockTimeout if a max lock timeout is set and passes, and
    // InternalError for a lock upgrade (e.g. IS to X) or a lock against the hierarchy.
    void lock(const ResourceId& resource, LockMode mode);

    // Releases one acquisition; the resource is freed once every recursive acquisition is released.
    void unlock(const ResourceId& resource);

    // MODE_NONE if not held.
    LockMode getLockMode(const ResourceId& resource) const;

    bool isLocked() const {
        return !held_.empty();
    }

    // Whether `mode` access to the database is allowed: by the database lock itself or by a
    // global S/X lock.
    bool isDbLockedForMode(std::string_view db, LockMode mode) const;

    // Whether `mode` access to the collection is allowed, directly or through a covering
    // database or global lock.
    bool isCollectionLockedForMode(const NamespaceString& nss, LockMode mode) const;

    // Later acquisitions give up after `timeout` instead of waiting forever.
    void setMaxLockTimeout(std::chrono::milliseconds timeout) {
        maxLockTimeout_ = timeout;
    }

    // Acquisitions that had to queue behind a conflicting lock.
    long long numWaits() const {
        return numWaits_;
    }

    // The locks released for a yield, in acquisition (hierarchy) order.
    struct LockSnapshot {
        std::vector<std::pair<ResourceId, LockMode>> locks;
    };

    // Whether saveLockStateAndUnlock may release everything: not if any lock is held
    // recursively, because an outer caller relies on it.
    bool canSaveLockState() const;

    // Releases every lock so that other operations can run. Requires canSaveLockState().
    void saveLockStateAndUnlock(LockSnapshot* snapshot);

    // Reacquires the locks of a snapshot; may wait, ignoring the max lock timeout.
    void restoreLockState(const LockSnapshot& snapshot);

private:
    struct HeldLock {
        LockMode mode;
        int count;
    };

    LockManager* lockManager_;
    LockerId id_;
    // Sorted by ResourceId, i.e. global, then databases, then collections.
    std::map<ResourceId, HeldLock> held_;
    std::optional<std::chrono::milliseconds> maxLockTimeout_;
    long long numWaits_ = 0;
};

} // namespace mongo
