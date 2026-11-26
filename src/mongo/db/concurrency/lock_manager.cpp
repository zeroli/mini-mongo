#include "mongo/db/concurrency/lock_manager.h"

#include <algorithm>

#include "mongo/util/assert_util.h"

namespace mongo {

bool LockManager::LockHead::isCompatible(LockMode mode) const {
    for (int granted = MODE_IS; granted < kLockModesCount; ++granted) {
        if (grantedCounts[granted] > 0 && conflicts(mode, static_cast<LockMode>(granted))) {
            return false;
        }
    }
    return true;
}

void LockManager::LockHead::grantPending() {
    while (!pending.empty() && isCompatible(pending.front().mode)) {
        pending.front().granted = true;
        ++grantedCounts[pending.front().mode];
        // splice keeps the node, so the waiter's iterator stays valid.
        granted.splice(granted.end(), pending, pending.begin());
    }
}

LockManager::LockResult LockManager::lock(const ResourceId& resource,
                                          LockMode mode,
                                          LockerId locker,
                                          std::optional<std::chrono::steady_clock::time_point> deadline) {
    invariant(mode != MODE_NONE);
    std::unique_lock<std::mutex> guard(mutex_);
    LockHead& head = heads_[resource];
    invariant(std::none_of(head.granted.begin(), head.granted.end(),
                           [&](const LockRequest& request) { return request.locker == locker; }));

    if (head.pending.empty() && head.isCompatible(mode)) {
        head.granted.push_back(LockRequest{locker, mode, true});
        ++head.grantedCounts[mode];
        return LockResult::kGranted;
    }

    const auto request = head.pending.insert(head.pending.end(), LockRequest{locker, mode, false});
    const auto isGranted = [&] { return request->granted; };
    if (!deadline) {
        granted_.wait(guard, isGranted);
        return LockResult::kGrantedAfterWait;
    }
    if (granted_.wait_until(guard, *deadline, isGranted)) {
        return LockResult::kGrantedAfterWait;
    }
    // Withdrawing a request at the front of the queue may unblock the ones behind it.
    head.pending.erase(request);
    head.grantPending();
    if (head.granted.empty() && head.pending.empty()) {
        heads_.erase(resource);
    }
    granted_.notify_all();
    return LockResult::kTimeout;
}

void LockManager::unlock(const ResourceId& resource, LockerId locker) {
    {
        std::lock_guard<std::mutex> guard(mutex_);
        const auto it = heads_.find(resource);
        invariant(it != heads_.end());
        LockHead& head = it->second;
        const auto request = std::find_if(head.granted.begin(), head.granted.end(),
                                          [&](const LockRequest& candidate) { return candidate.locker == locker; });
        invariant(request != head.granted.end());
        --head.grantedCounts[request->mode];
        head.granted.erase(request);
        head.grantPending();
        if (head.granted.empty() && head.pending.empty()) {
            heads_.erase(it);
        }
    }
    granted_.notify_all();
}

std::vector<LockManager::ResourceInfo> LockManager::getLockInfo() const {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<ResourceInfo> result;
    for (const auto& [resource, head] : heads_) {
        ResourceInfo info{resource, {}, {}};
        for (const LockRequest& request : head.granted) {
            info.granted.push_back(RequestInfo{request.locker, request.mode});
        }
        for (const LockRequest& request : head.pending) {
            info.pending.push_back(RequestInfo{request.locker, request.mode});
        }
        result.push_back(std::move(info));
    }
    return result;
}

} // namespace mongo
