#pragma once

#include <map>
#include <mutex>

#include "mongo/db/storage/record_store.h"
#include "mongo/util/shared_buffer.h"

namespace mongo {

// An in-memory RecordStore backed by std::map<RecordId, buffer>.
//
// Writes take effect immediately and register rollback handlers with the RecoveryUnit.
// Each record lives in its own immutable SharedBuffer; an update installs a new buffer, so
// RecordData handed out earlier stays valid and keeps showing the old version.
//
// Collection locks keep writers of one collection apart, but the durable catalog's table is
// shared by all databases, so the store also guards its map with a mutex.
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

protected:
    struct StoredRecord {
        SharedBuffer buffer;
        int size;
    };

    static StoredRecord copyRecord(const char* data, int size);

    // The caller holds mutex_.
    void putRecord(const RecordId& id, StoredRecord record);
    void eraseRecord(const RecordId& id);

    mutable std::mutex mutex_;
    std::map<RecordId, StoredRecord> records_;
    long long dataSize_ = 0;
    long long nextId_ = 1;

private:
    class Cursor;
};

} // namespace mongo
