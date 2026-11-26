#include "mongo/db/repl/background_sync.h"

#include <iostream>

#include "mongo/bson/bsonobjbuilder.h"
#include "mongo/db/repl/oplog.h"
#include "mongo/db/repl/replication_coordinator.h"
#include "mongo/db/service_context.h"
#include "mongo/util/assert_util.h"

namespace mongo {
namespace repl {

namespace {

constexpr long long kBatchSize = 500;

} // namespace

BackgroundSync::BackgroundSync(ServiceContext* service, Connector connect, std::chrono::milliseconds idleWait)
    : service_(service), connect_(std::move(connect)), idleWait_(idleWait) {}

BackgroundSync::~BackgroundSync() {
    shutdown();
}

void BackgroundSync::start() {
    thread_ = std::thread([this] { run(); });
}

void BackgroundSync::shutdown() {
    {
        std::lock_guard<std::mutex> guard(mutex_);
        stopping_ = true;
    }
    wakeUp_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

bool BackgroundSync::sleepFor(std::chrono::milliseconds duration) {
    std::unique_lock<std::mutex> lock(mutex_);
    return !wakeUp_.wait_for(lock, duration, [this] { return stopping_; });
}

long long BackgroundSync::syncOnce(DBClientBase& source) {
    auto opCtx = service_->makeOperationContext();
    LocalOplog* oplog = service_->getReplicationCoordinator()->getOplog();
    // The _id index makes this a seek to the first entry after the last one applied.
    BSONObjBuilder filter;
    {
        BSONObjBuilder after(filter.subobjStart("_id"));
        after.append("$gt", oplog->lastTimestamp());
    }
    BSONObj reply = source.runCommandChecked(
        "local", BSON("find" << "oplog.rs" << "filter" << filter.obj() << "sort" << BSON("_id" << 1) << "batchSize"
                             << kBatchSize));
    long long applied = 0;
    const char* batchField = "firstBatch";
    while (true) {
        const BSONObj cursor = reply["cursor"].embeddedObject();
        for (const BSONElement& entry : cursor[batchField].embeddedObject()) {
            uassertStatusOK(applyOplogEntry(opCtx.get(), entry.embeddedObject()));
            ++applied;
        }
        const long long cursorId = cursor["id"].numberLong();
        if (cursorId == 0) {
            break;
        }
        reply = source.runCommandChecked(
            "local", BSON("getMore" << cursorId << "collection" << "oplog.rs" << "batchSize" << kBatchSize));
        batchField = "nextBatch";
    }
    numApplied_ += applied;
    return applied;
}

void BackgroundSync::run() {
    std::unique_ptr<DBClientBase> source;
    while (true) {
        try {
            if (!source) {
                source = connect_();
            }
            if (syncOnce(*source) == 0 && !sleepFor(idleWait_)) {
                return;
            }
            std::lock_guard<std::mutex> guard(mutex_);
            if (stopping_) {
                return;
            }
        } catch (const DBException& exception) {
            std::cerr << "replication: " << exception.what() << "; retrying" << std::endl;
            source.reset();
            if (!sleepFor(std::chrono::milliseconds(1'000))) {
                return;
            }
        }
    }
}

} // namespace repl
} // namespace mongo
