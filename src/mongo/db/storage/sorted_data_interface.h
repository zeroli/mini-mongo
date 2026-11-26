#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "mongo/base/status.h"
#include "mongo/bson/bsonobj.h"
#include "mongo/bson/ordering.h"
#include "mongo/db/operation_context.h"
#include "mongo/db/record_id.h"

namespace mongo {

// One index entry: the key (field names empty, e.g. {"": 1, "": "x"}) and the record it points to.
struct IndexKeyEntry {
    BSONObj key;
    RecordId loc;
};

// The storage engine side of an index: an ordered set of KeyStrings, each ending with a
// RecordId (see key_string.h). Like RecordStore it knows nothing about BSON documents or key
// patterns; generating keys and enforcing uniqueness are the job of IndexAccessMethod.
// All writes must happen inside a WriteUnitOfWork.
class SortedDataInterface {
public:
    // Walks entries in KeyString order (or reverse order). Like SeekableRecordCursor, it survives
    // concurrent inserts and deletes: next() continues after the last entry returned.
    class Cursor {
    public:
        virtual ~Cursor() = default;

        // Forward: positions on the first entry >= keyString. Backward: on the last entry
        // <= keyString. Use a discriminator to seek before/after all entries equal to a key.
        virtual std::optional<IndexKeyEntry> seek(std::string_view keyString) = 0;

        // The next entry, or nullopt at the end. Starts at the first entry if never positioned.
        virtual std::optional<IndexKeyEntry> next() = 0;

        virtual void save() = 0;
        virtual bool restore() = 0;
    };

    SortedDataInterface(std::string ident, Ordering ordering, bool unique)
        : ident_(std::move(ident)), ordering_(ordering), unique_(unique) {}
    virtual ~SortedDataInterface() = default;

    SortedDataInterface(const SortedDataInterface&) = delete;
    SortedDataInterface& operator=(const SortedDataInterface&) = delete;

    const std::string& ident() const {
        return ident_;
    }

    Ordering getOrdering() const {
        return ordering_;
    }

    bool isUnique() const {
        return unique_;
    }

    // `keyString` must end with a RecordId; `key` is the BSON form kept alongside. Inserting an
    // entry that already exists is a no-op. Does not check uniqueness: call dupKeyCheck first.
    virtual void insert(OperationContext* opCtx, const std::string& keyString, const BSONObj& key) = 0;

    // Removes the entry if present.
    virtual void unindex(OperationContext* opCtx, const std::string& keyString) = 0;

    // DuplicateKey if an entry with the same key but a different RecordId exists.
    virtual Status dupKeyCheck(OperationContext* opCtx, std::string_view keyString) const = 0;

    // The RecordId of the first entry whose key equals `keyWithoutRecordId` (as built with
    // Discriminator::kInclusive and no RecordId).
    virtual std::optional<RecordId> findLoc(OperationContext* opCtx, std::string_view keyWithoutRecordId) const = 0;

    virtual long long numEntries(OperationContext* opCtx) const = 0;

    virtual std::unique_ptr<Cursor> newCursor(OperationContext* opCtx, bool forward = true) const = 0;

private:
    std::string ident_;
    Ordering ordering_;
    bool unique_;
};

} // namespace mongo
