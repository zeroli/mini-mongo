#include "mongo/db/storage/storage_background_tasks.h"

#include "mongo/db/service_context.h"

namespace mongo {

StorageBackgroundTasks::StorageBackgroundTasks(ServiceContext* service,
                                               std::chrono::milliseconds journalCommitInterval,
                                               std::chrono::milliseconds checkpointInterval)
    : service_(service),
      journalCommitInterval_(journalCommitInterval),
      checkpointInterval_(checkpointInterval),
      thread_([this] { run(); }) {}

StorageBackgroundTasks::~StorageBackgroundTasks() {
    shutdown();
}

void StorageBackgroundTasks::shutdown() {
    {
        std::lock_guard<std::mutex> guard(mutex_);
        stopping_ = true;
    }
    wakeUp_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void StorageBackgroundTasks::run() {
    auto nextCheckpoint = std::chrono::steady_clock::now() + checkpointInterval_;
    std::unique_lock<std::mutex> lock(mutex_);
    while (!wakeUp_.wait_for(lock, journalCommitInterval_, [this] { return stopping_; })) {
        lock.unlock();
        service_->getStorageEngine()->flushJournal();
        if (std::chrono::steady_clock::now() >= nextCheckpoint) {
            service_->checkpoint();
            nextCheckpoint = std::chrono::steady_clock::now() + checkpointInterval_;
        }
        lock.lock();
    }
}

} // namespace mongo
