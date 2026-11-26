#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <random>

#include "mongo/db/namespace_string.h"
#include "mongo/db/query/plan_executor.h"

namespace mongo {

class CursorManager;

// A query whose results did not fit in one batch, parked on the server until the client asks
// for more with getMore. Identified by a random 64-bit cursor id.
struct ClientCursor {
    long long id;
    NamespaceString nss;
    std::unique_ptr<PlanExecutor> executor;
    long long numReturned = 0;
    // A getMore is using the cursor; nobody else may touch the executor.
    bool pinned = false;
    // killCursors arrived while pinned: remove the cursor when the pin is released.
    bool killPending = false;
};

// Exclusive use of a cursor for the duration of one getMore (MongoDB's ClientCursorPin).
// Releasing the pin parks the cursor again, or removes it after deleteUnderlying().
class ClientCursorPin {
public:
    ClientCursorPin(CursorManager* manager, ClientCursor* cursor) : manager_(manager), cursor_(cursor) {}
    ~ClientCursorPin();

    ClientCursorPin(const ClientCursorPin&) = delete;
    ClientCursorPin& operator=(const ClientCursorPin&) = delete;

    ClientCursor* getCursor() const {
        return cursor_;
    }

    // The cursor is exhausted or broken: remove it when the pin is released.
    void deleteUnderlying() {
        deleteUnderlying_ = true;
    }

private:
    CursorManager* manager_;
    ClientCursor* cursor_;
    bool deleteUnderlying_ = false;
};

// All open cursors of the server, shared by every connection thread. MongoDB also times out idle
// cursors after 10 minutes.
class CursorManager {
public:
    // Takes ownership of a detached, saved executor. Returns the new cursor id (never 0).
    long long registerCursor(std::unique_ptr<PlanExecutor> executor);

    // Throws CursorNotFound if there is no such cursor and CursorInUse if another operation has
    // it pinned.
    std::unique_ptr<ClientCursorPin> pinCursor(long long id);

    // Returns whether the cursor existed. A pinned cursor is removed when its pin is released.
    bool killCursor(long long id);

    std::size_t numOpenCursors() const;

    // Called by ~ClientCursorPin.
    void unpin(ClientCursor* cursor, bool deleteCursor);

private:
    mutable std::mutex mutex_;
    std::map<long long, std::unique_ptr<ClientCursor>> cursors_;
    std::mt19937_64 random_{std::random_device()()};
};

} // namespace mongo
