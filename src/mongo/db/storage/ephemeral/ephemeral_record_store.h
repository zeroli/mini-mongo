#pragma once

#include <map>

#include "mongo/db/storage/record_store.h"
#include "mongo/util/shared_buffer.h"

namespace mongo {

// An in-memory RecordStore backed by std::map<RecordId, buffer>.
//
// Writes take effect immediately and register rollback handlers with the RecoveryUnit.
// Each record lives in its own immutable SharedBuffer; an update installs a new buffer, so
// RecordData handed out earlier stays valid and keeps showing the old version.
// Not thread-safe: concurrency control arrives with locking in Step 15.
class EphemeralRecordStore : public RecordStore {
public:
    explicit EphemeralRecordStore(std::string ident) : RecordStore(std::move(ident)) {}

    const char* name() const override {
        return "ephemeral";
    }

    long long numRecords(OperationContext* opCtx) const override;
    long long dataSize(OperationContext* opCtx) const override;
    bool findRecord(OperationContext* opCtx, const RecordId& id, RecordData* out) const override;
    StatusWith<RecordId> insertRecord(OperationContext* opCtx, const char* data, int size) override;
    Status updateRecord(OperationContext* opCtx, const RecordId& id, const char* data, int size) override;
    void deleteRecord(OperationContext* opCtx, const RecordId& id) override;
    Status truncate(OperationContext* opCtx) override;
    std::unique_ptr<SeekableRecordCursor> getCursor(OperationContext* opCtx,
                                                    bool forward) const override;

private:
    class Cursor;

    struct StoredRecord {
        SharedBuffer buffer;
        int size;
    };

    void putRecord(const RecordId& id, StoredRecord record);
    void eraseRecord(const RecordId& id);

    std::map<RecordId, StoredRecord> records_;
    long long dataSize_ = 0;
    long long nextId_ = 1;
};

} // namespace mongo
