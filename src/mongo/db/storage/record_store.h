#pragma once

#include <memory>
#include <optional>
#include <string>

#include "mongo/base/status_with.h"
#include "mongo/db/operation_context.h"
#include "mongo/db/record_id.h"
#include "mongo/db/storage/record_data.h"

namespace mongo {

// Iterates over the records of a RecordStore in RecordId order (or reverse order).
//
// A cursor may outlive modifications of the store: between save() and restore() other
// operations may insert or delete records, and the cursor then continues after the last
// record it returned, even if that record was deleted. Query execution saves cursors when it
// yields locks (Step 15).
class SeekableRecordCursor {
public:
    virtual ~SeekableRecordCursor() = default;

    // The next record, or nullopt at the end. Once exhausted, the cursor stays exhausted.
    virtual std::optional<Record> next() = 0;

    // Positions on `id`. Returns nullopt if it does not exist; next() then continues after `id`.
    virtual std::optional<Record> seekExact(const RecordId& id) = 0;

    virtual void save() = 0;

    // Returns false if the cursor can no longer be used.
    virtual bool restore() = 0;
};

// One collection's records: an unordered heap of byte strings addressed by RecordId. Knows
// nothing about BSON, indexes or names; those live in the layers above (Steps 6 and 10).
// All writes must happen inside a WriteUnitOfWork.
class RecordStore {
public:
    explicit RecordStore(std::string ident) : ident_(std::move(ident)) {}
    virtual ~RecordStore() = default;

    RecordStore(const RecordStore&) = delete;
    RecordStore& operator=(const RecordStore&) = delete;

    // The storage engine's name for this table, e.g. "collection-7".
    const std::string& ident() const {
        return ident_;
    }

    // The storage engine implementation, e.g. "ephemeral".
    virtual const char* name() const = 0;

    virtual long long numRecords(OperationContext* opCtx) const = 0;

    // Sum of record sizes in bytes.
    virtual long long dataSize(OperationContext* opCtx) const = 0;

    // Returns false if `id` does not exist.
    virtual bool findRecord(OperationContext* opCtx, const RecordId& id, RecordData* out) const = 0;

    // Like findRecord but the record must exist.
    RecordData dataFor(OperationContext* opCtx, const RecordId& id) const;

    // Copies the bytes and assigns a new, never reused RecordId.
    virtual StatusWith<RecordId> insertRecord(OperationContext* opCtx, const char* data, int size) = 0;

    // Replaces the bytes of an existing record; fails with NoSuchKey if it is missing.
    virtual Status updateRecord(OperationContext* opCtx, const RecordId& id, const char* data, int size) = 0;

    // The record must exist.
    virtual void deleteRecord(OperationContext* opCtx, const RecordId& id) = 0;

    // Removes all records.
    virtual Status truncate(OperationContext* opCtx) = 0;

    virtual std::unique_ptr<SeekableRecordCursor> getCursor(OperationContext* opCtx,
                                                            bool forward = true) const = 0;

private:
    std::string ident_;
};

} // namespace mongo
