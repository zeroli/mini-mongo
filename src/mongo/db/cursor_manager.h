#pragma once

#include <map>
#include <memory>
#include <random>

#include "mongo/db/namespace_string.h"
#include "mongo/db/query/plan_executor.h"

namespace mongo {

// A query whose results did not fit in one batch, parked on the server until the client asks
// for more with getMore. Identified by a random 64-bit cursor id.
struct ClientCursor {
    long long id;
    NamespaceString nss;
    std::unique_ptr<PlanExecutor> executor;
    long long numReturned = 0;
};

// All open cursors of the server. MongoDB also times out idle cursors after 10 minutes and pins
// a cursor while a getMore uses it; mini-mongo is single-threaded so far.
class CursorManager {
public:
    // Takes ownership of a detached, saved executor. Returns the new cursor id (never 0).
    long long registerCursor(std::unique_ptr<PlanExecutor> executor);

    // nullptr if there is no such cursor.
    ClientCursor* find(long long id);

    // Returns whether a cursor was removed.
    bool erase(long long id);

    std::size_t numOpenCursors() const {
        return cursors_.size();
    }

private:
    std::map<long long, ClientCursor> cursors_;
    std::mt19937_64 random_{std::random_device()()};
};

} // namespace mongo
