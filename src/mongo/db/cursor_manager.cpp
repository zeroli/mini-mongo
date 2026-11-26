#include "mongo/db/cursor_manager.h"

namespace mongo {

long long CursorManager::registerCursor(std::unique_ptr<PlanExecutor> executor) {
    // Random ids make it hard for one client to guess and steal another client's cursor.
    long long id = 0;
    do {
        id = static_cast<long long>(random_() & 0x7FFF'FFFF'FFFF'FFFFULL);
    } while (id == 0 || cursors_.count(id) > 0);
    NamespaceString nss = executor->nss();
    cursors_.emplace(id, ClientCursor{id, std::move(nss), std::move(executor)});
    return id;
}

ClientCursor* CursorManager::find(long long id) {
    const auto it = cursors_.find(id);
    return it == cursors_.end() ? nullptr : &it->second;
}

bool CursorManager::erase(long long id) {
    return cursors_.erase(id) > 0;
}

} // namespace mongo
