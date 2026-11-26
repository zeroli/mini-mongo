#pragma once

#include <memory>
#include <string>

#include "mongo/db/storage/durable/journal.h"
#include "mongo/db/storage/ephemeral/ephemeral_kv_engine.h"

namespace mongo {

// A storage engine whose committed writes survive restarts and crashes, built like WiredTiger
// with its cache, log and checkpoints, but much simpler:
//
//   - The tables live in memory, exactly as in the ephemeral engine.
//   - Every committed unit of work is appended to the journal (write-ahead log) as physical
//     redo operations: "record 7 of collection-3 now has these bytes", "index entry X removed".
//   - A checkpoint writes all tables to <dbpath>/checkpoint.bson (atomically, via a temporary
//     file) together with the LSN of the last journal entry it contains, then empties the journal.
//   - Startup recovery loads the checkpoint and replays the journal entries after its LSN.
//
// Rolled-back units of work never reach the journal, so recovery has nothing to undo: a redo-only
// log, like WiredTiger's.
class DurableKVEngine : public EphemeralKVEngine {
public:
    // What startup recovery did; mongod logs it.
    struct RecoveryStats {
        bool fromCheckpoint = false;
        long long checkpointLsn = 0;
        long long entriesApplied = 0;
        // Already contained in the checkpoint: the crash came between writing the checkpoint and
        // emptying the journal.
        long long entriesSkipped = 0;
        std::size_t tornBytes = 0;
    };

    // Opens the engine on the directory `dbpath` and recovers its data. Throws NonExistentPath if
    // the directory does not exist. Ends with a fresh checkpoint.
    explicit DurableKVEngine(std::string dbpath);

    const char* name() const override {
        return "durable";
    }

    bool isDurable() const override {
        return true;
    }

    std::unique_ptr<RecoveryUnit> newRecoveryUnit() override;
    Status createRecordStore(OperationContext* opCtx, std::string_view ident) override;
    Status createSortedDataInterface(OperationContext* opCtx,
                                     std::string_view ident,
                                     Ordering ordering,
                                     bool unique) override;
    Status dropIdent(OperationContext* opCtx, std::string_view ident) override;
    void flushJournal() override;
    void checkpoint() override;

    const RecoveryStats& recoveryStats() const {
        return recoveryStats_;
    }

    long long lastLsn() const {
        return journal_->lastLsn();
    }

    static std::string checkpointPath(const std::string& dbpath);
    static std::string journalPath(const std::string& dbpath);

protected:
    std::unique_ptr<EphemeralRecordStore> makeRecordStore(const std::string& ident) override;
    std::unique_ptr<EphemeralSortedDataInterface> makeSortedDataInterface(const std::string& ident,
                                                                          Ordering ordering,
                                                                          bool unique) override;

private:
    // Returns the LSN the checkpoint was taken at.
    long long loadCheckpoint(const std::string& bytes);
    void applyOp(const BSONObj& op);

    std::string dbpath_;
    std::unique_ptr<Journal> journal_;
    RecoveryStats recoveryStats_;
};

} // namespace mongo
