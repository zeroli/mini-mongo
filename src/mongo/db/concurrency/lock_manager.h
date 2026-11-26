#pragma once

#include <chrono>
#include <condition_variable>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <vector>

#include "mongo/db/concurrency/lock_manager_defs.h"

namespace mongo {

// Identifies who holds or waits for a lock: one per Locker, i.e. per operation.
using LockerId = unsigned long long;

// Grants and queues lock requests on resources, like MongoDB's LockManager
// (src/mongo/db/concurrency/lock_manager.cpp).
//
// Each resource has a granted list and a FIFO queue of pending requests. A new request is granted
// at once only if it is compatible with every granted mode and nobody is queued; otherwise it
// waits. On every release the queue is granted front to back until the first request that still
// conflicts. Strict FIFO means a stream of readers cannot starve a writer: once an X request is
// queued, later S requests line up behind it.
//
// MongoDB spreads resources over many partitioned buckets, each with its own mutex, and wakes
// exactly the granted waiter. mini-mongo uses one mutex and one condition variable for all.
class LockManager {
public:
    enum class LockResult {
        kGranted,          // Granted without waiting.
        kGrantedAfterWait, // Had to queue first.
        kTimeout,          // Not granted before the deadline; the request was withdrawn.
    };

    // Blocks until `locker` holds `resource` in `mode`, or until `deadline` (forever if nullopt).
    // A locker may hold each resource at most once; recursion and modes are the Locker's job.
    LockResult lock(const ResourceId& resource,
                    LockMode mode,
                    LockerId locker,
                    std::optional<std::chrono::steady_clock::time_point> deadline);

    // Releases the granted request of `locker` and grants waiters that no longer conflict.
    void unlock(const ResourceId& resource, LockerId locker);

    struct RequestInfo {
        LockerId locker;
        LockMode mode;
    };

    struct ResourceInfo {
        ResourceId resource;
        std::vector<RequestInfo> granted;
        std::vector<RequestInfo> pending;  // In queue order.
    };

    // Every resource with granted or pending requests, sorted; what the lockInfo command shows.
    std::vector<ResourceInfo> getLockInfo() const;

private:
    struct LockRequest {
        LockerId locker;
        LockMode mode;
        bool granted = false;
    };

    struct LockHead {
        std::list<LockRequest> granted;
        std::list<LockRequest> pending;
        int grantedCounts[kLockModesCount] = {};

        bool isCompatible(LockMode mode) const;
        // Moves queued requests to the granted list until the first one that conflicts.
        void grantPending();
    };

    mutable std::mutex mutex_;
    // Signalled whenever requests are granted; each waiter checks its own request.
    std::condition_variable granted_;
    std::map<ResourceId, LockHead> heads_;
};

} // namespace mongo
