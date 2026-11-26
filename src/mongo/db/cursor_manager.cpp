#include "mongo/db/cursor_manager.h"

#include "mongo/util/assert_util.h"

namespace mongo {

ClientCursorPin::~ClientCursorPin() {
    manager_->unpin(cursor_, deleteUnderlying_);
}

long long CursorManager::registerCursor(std::unique_ptr<PlanExecutor> executor) {
    std::lock_guard<std::mutex> guard(mutex_);
    // Random ids make it hard for one client to guess and steal another client's cursor.
    long long id = 0;
    do {
        id = static_cast<long long>(random_() & 0x7FFF'FFFF'FFFF'FFFFULL);
    } while (id == 0 || cursors_.count(id) > 0);
    auto cursor = std::make_unique<ClientCursor>();
    cursor->id = id;
    cursor->nss = executor->nss();
    cursor->executor = std::move(executor);
    cursors_.emplace(id, std::move(cursor));
    return id;
}

std::unique_ptr<ClientCursorPin> CursorManager::pinCursor(long long id) {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto it = cursors_.find(id);
    uassert(ErrorCodes::CursorNotFound, "cursor id " + std::to_string(id) + " not found",
            it != cursors_.end() && !it->second->killPending);
    ClientCursor* cursor = it->second.get();
    uassert(ErrorCodes::CursorInUse, "cursor id " + std::to_string(id) + " is already in use", !cursor->pinned);
    cursor->pinned = true;
    return std::make_unique<ClientCursorPin>(this, cursor);
}

void CursorManager::unpin(ClientCursor* cursor, bool deleteCursor) {
    std::unique_ptr<ClientCursor> removed;
    {
        std::lock_guard<std::mutex> guard(mutex_);
        cursor->pinned = false;
        if (deleteCursor || cursor->killPending) {
            const auto it = cursors_.find(cursor->id);
            removed = std::move(it->second);
            cursors_.erase(it);
        }
    }
    // The executor is destroyed outside the mutex.
}

bool CursorManager::killCursor(long long id) {
    std::unique_ptr<ClientCursor> removed;
    {
        std::lock_guard<std::mutex> guard(mutex_);
        const auto it = cursors_.find(id);
        if (it == cursors_.end() || it->second->killPending) {
            return false;
        }
        if (it->second->pinned) {
            it->second->killPending = true;
            return true;
        }
        removed = std::move(it->second);
        cursors_.erase(it);
    }
    return true;
}

std::size_t CursorManager::numOpenCursors() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return cursors_.size();
}

} // namespace mongo
