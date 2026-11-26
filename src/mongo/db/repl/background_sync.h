#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "mongo/client/dbclient_base.h"

namespace mongo {

class ServiceContext;

namespace repl {

// What makes a secondary follow its primary (MongoDB's BackgroundSync, OplogFetcher and
// OplogApplier in one): ask the sync source for the oplog entries after the last one applied
// here, apply them in order, repeat.
//
// The position needs no separate bookkeeping: applied entries go into this server's own oplog, so
// its newest timestamp is where to continue, also after a restart.
class BackgroundSync {
public:
    using Connector = std::function<std::unique_ptr<DBClientBase>()>;

    // `connect` opens a connection to the sync source; `idleWait` is the pause when there is
    // nothing new (MongoDB uses a tailable awaitData cursor instead of polling).
    BackgroundSync(ServiceContext* service, Connector connect, std::chrono::milliseconds idleWait);
    ~BackgroundSync();

    BackgroundSync(const BackgroundSync&) = delete;
    BackgroundSync& operator=(const BackgroundSync&) = delete;

    // Starts the thread that calls syncOnce() in a loop, reconnecting after errors.
    void start();
    void shutdown();

    // Fetches every entry the source has after our last one and applies it. Returns how many.
    long long syncOnce(DBClientBase& source);

    long long numApplied() const {
        return numApplied_;
    }

private:
    void run();
    // Waits up to `duration`; returns false when shutting down.
    bool sleepFor(std::chrono::milliseconds duration);

    ServiceContext* service_;
    Connector connect_;
    std::chrono::milliseconds idleWait_;
    std::mutex mutex_;
    std::condition_variable wakeUp_;
    bool stopping_ = false;
    std::atomic<long long> numApplied_{0};
    std::thread thread_;
};

} // namespace repl
} // namespace mongo
