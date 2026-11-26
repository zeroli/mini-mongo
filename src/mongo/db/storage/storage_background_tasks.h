#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace mongo {

class ServiceContext;

// mongod's storage threads in one (MongoDB has a JournalFlusher and a Checkpointer):
//   - every `journalCommitInterval` it syncs the journal, so a power failure loses at most that
//     much of the acknowledged writes (group commit: one fsync for many commits);
//   - every `checkpointInterval` it takes a checkpoint, which bounds the journal and with it the
//     recovery time.
class StorageBackgroundTasks {
public:
    StorageBackgroundTasks(ServiceContext* service,
                           std::chrono::milliseconds journalCommitInterval,
                           std::chrono::milliseconds checkpointInterval);
    ~StorageBackgroundTasks();

    StorageBackgroundTasks(const StorageBackgroundTasks&) = delete;
    StorageBackgroundTasks& operator=(const StorageBackgroundTasks&) = delete;

    // Stops the thread; idempotent.
    void shutdown();

private:
    void run();

    ServiceContext* service_;
    std::chrono::milliseconds journalCommitInterval_;
    std::chrono::milliseconds checkpointInterval_;
    std::mutex mutex_;
    std::condition_variable wakeUp_;
    bool stopping_ = false;
    std::thread thread_;
};

} // namespace mongo
