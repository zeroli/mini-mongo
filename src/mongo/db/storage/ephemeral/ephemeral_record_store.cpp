#include "mongo/db/storage/ephemeral/ephemeral_record_store.h"

#include <cstring>

#include "mongo/util/assert_util.h"

namespace mongo {

namespace {

void assertInUnitOfWork(OperationContext* opCtx) {
    invariant(opCtx->recoveryUnit()->inUnitOfWork());
}

} // namespace

// Re-seeks from the last returned RecordId on every call. That costs O(log n) per record but
// makes the cursor immune to concurrent inserts and deletes without any save/restore work.
class EphemeralRecordStore::Cursor : public SeekableRecordCursor {
public:
    Cursor(const EphemeralRecordStore* store, bool forward) : store_(store), forward_(forward) {}

    std::optional<Record> next() override {
        if (exhausted_) {
            return std::nullopt;
        }
        std::lock_guard<std::mutex> guard(store_->mutex_);
        const auto& records = store_->records_;
        auto it = records.end();
        if (forward_) {
            it = lastId_ ? records.upper_bound(*lastId_) : records.begin();
        } else {
            auto upper = lastId_ ? records.lower_bound(*lastId_) : records.end();
            if (upper != records.begin()) {
                it = std::prev(upper);
            }
        }
        if (it == records.end()) {
            exhausted_ = true;
            return std::nullopt;
        }
        lastId_ = it->first;
        return Record{it->first, RecordData(it->second.buffer, it->second.size)};
    }

    std::optional<Record> seekExact(const RecordId& id) override {
        exhausted_ = false;
        lastId_ = id;
        std::lock_guard<std::mutex> guard(store_->mutex_);
        const auto it = store_->records_.find(id);
        if (it == store_->records_.end()) {
            return std::nullopt;
        }
        return Record{it->first, RecordData(it->second.buffer, it->second.size)};
    }

    void save() override {}

    bool restore() override {
        return true;
    }

private:
    const EphemeralRecordStore* store_;
    bool forward_;
    std::optional<RecordId> lastId_;
    bool exhausted_ = false;
};

EphemeralRecordStore::StoredRecord EphemeralRecordStore::copyRecord(const char* data, int size) {
    SharedBuffer buffer = SharedBuffer::allocate(size);
    std::memcpy(buffer.get(), data, size);
    return StoredRecord{std::move(buffer), size};
}

long long EphemeralRecordStore::numRecords(OperationContext*) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return static_cast<long long>(records_.size());
}

long long EphemeralRecordStore::dataSize(OperationContext*) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return dataSize_;
}

bool EphemeralRecordStore::findRecord(OperationContext*, const RecordId& id, RecordData* out) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto it = records_.find(id);
    if (it == records_.end()) {
        return false;
    }
    *out = RecordData(it->second.buffer, it->second.size);
    return true;
}

void EphemeralRecordStore::putRecord(const RecordId& id, StoredRecord record) {
    auto it = records_.find(id);
    if (it != records_.end()) {
        dataSize_ -= it->second.size;
        it->second = std::move(record);
        dataSize_ += it->second.size;
    } else {
        dataSize_ += record.size;
        records_.emplace(id, std::move(record));
    }
}

void EphemeralRecordStore::eraseRecord(const RecordId& id) {
    const auto it = records_.find(id);
    invariant(it != records_.end());
    dataSize_ -= it->second.size;
    records_.erase(it);
}

StatusWith<RecordId> EphemeralRecordStore::insertRecord(OperationContext* opCtx,
                                                        const char* data,
                                                        int size) {
    assertInUnitOfWork(opCtx);
    std::lock_guard<std::mutex> guard(mutex_);
    // Ids are never reused, even if this insert rolls back.
    const RecordId id(nextId_++);
    putRecord(id, copyRecord(data, size));
    opCtx->recoveryUnit()->onRollback([this, id] {
        std::lock_guard<std::mutex> rollbackGuard(mutex_);
        eraseRecord(id);
    });
    return id;
}

Status EphemeralRecordStore::updateRecord(OperationContext* opCtx,
                                          const RecordId& id,
                                          const char* data,
                                          int size) {
    assertInUnitOfWork(opCtx);
    std::lock_guard<std::mutex> guard(mutex_);
    const auto it = records_.find(id);
    if (it == records_.end()) {
        return Status(ErrorCodes::NoSuchKey, "no record with " + id.toString());
    }
    StoredRecord previous = it->second;
    putRecord(id, copyRecord(data, size));
    opCtx->recoveryUnit()->onRollback([this, id, previous] {
        std::lock_guard<std::mutex> rollbackGuard(mutex_);
        putRecord(id, previous);
    });
    return Status::OK();
}

void EphemeralRecordStore::deleteRecord(OperationContext* opCtx, const RecordId& id) {
    assertInUnitOfWork(opCtx);
    std::lock_guard<std::mutex> guard(mutex_);
    const auto it = records_.find(id);
    invariant(it != records_.end());
    StoredRecord previous = it->second;
    eraseRecord(id);
    opCtx->recoveryUnit()->onRollback([this, id, previous] {
        std::lock_guard<std::mutex> rollbackGuard(mutex_);
        putRecord(id, previous);
    });
}

Status EphemeralRecordStore::truncate(OperationContext* opCtx) {
    assertInUnitOfWork(opCtx);
    std::lock_guard<std::mutex> guard(mutex_);
    auto previousRecords = std::make_shared<std::map<RecordId, StoredRecord>>(std::move(records_));
    const long long previousDataSize = dataSize_;
    records_.clear();
    dataSize_ = 0;
    opCtx->recoveryUnit()->onRollback([this, previousRecords, previousDataSize] {
        std::lock_guard<std::mutex> rollbackGuard(mutex_);
        records_ = std::move(*previousRecords);
        dataSize_ = previousDataSize;
    });
    return Status::OK();
}

std::unique_ptr<SeekableRecordCursor> EphemeralRecordStore::getCursor(OperationContext*,
                                                                      bool forward) const {
    return std::make_unique<Cursor>(this, forward);
}

} // namespace mongo
